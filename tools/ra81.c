/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/ra81_image.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

enum operation { IMPORT, CHECK, EXPORT, RECOVER };

struct mapping {
    uint32_t lbn;
    uint32_t rbn;
};

/* One workspace per offline invocation, independent of the image size. */
static struct {
    uint8_t anchor[MSCPD_RA81_ANCHOR_BYTES];
    uint8_t bank[MSCPD_RA81_BANK_BYTES];
    uint8_t rct[MSCPD_RA81_RCT_BYTES];
    struct mscpd_ra81_scratch scratch;
    struct mapping mappings[MSCPD_RA81_SPARES];
    size_t count;
    bool forced;
    uint8_t buffer[1024U * 1024U];
} image;

#define SPAN(a) ((struct mscpd_span){(a), sizeof(a)})
#define MUT(a) ((struct mscpd_mut_span){(a), sizeof(a)})

static bool fail(const char *what)
{
    fprintf(stderr, "mscpd-ra81: %s\n", what);
    return false;
}

static bool io_error(const char *what)
{
    int error = errno;
    fprintf(stderr, "mscpd-ra81: %s: %s\n", what, strerror(error));
    return false;
}

static bool transfer(int fd, bool write_data, void *data, size_t size, off_t offset)
{
    uint8_t *p = data;
    while (size != 0U) {
        ssize_t n = write_data ? pwrite(fd, p, size, offset) : pread(fd, p, size, offset);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return io_error(write_data ? "write" : "read");
        }
        if (n == 0) {
            return fail(write_data ? "short write" : "unexpected end of file");
        }
        p += n;
        size -= (size_t)n;
        offset += n;
    }
    return true;
}

static off_t table_offset(uint32_t copy)
{
    return MSCPD_RA81_RCT_OFFSET + copy * MSCPD_RA81_STRIDE * MSCPD_RA81_SECTOR;
}

static bool write_metadata(int fd, uint64_t serial)
{
    if (!mscpd_ra81_format_copy(MUT(image.rct), serial)
        || !mscpd_ra81_init_metadata(MUT(image.anchor), MUT(image.bank), SPAN(image.rct), serial)) {
        return fail("cannot format RCT");
    }
    for (uint32_t i = 0U; i < MSCPD_RA81_COPIES; ++i) {
        if (!transfer(fd, true, image.rct, sizeof(image.rct), table_offset(i))) {
            return false;
        }
    }
    return transfer(fd, true, image.bank, sizeof(image.bank), MSCPD_RA81_BANK_OFFSET)
        && transfer(fd, true, image.anchor, sizeof(image.anchor), 0)
        && transfer(fd, true, image.anchor, sizeof(image.anchor), MSCPD_RA81_MIRROR_OFFSET);
}

static int compare_lbn(const void *left, const void *right)
{
    const struct mapping *a = left;
    const struct mapping *b = right;
    return (a->lbn > b->lbn) - (a->lbn < b->lbn);
}

/* A damaged copy is repairable only if the committed checksums for that
 * very copy match the three independently verified donors. */
static bool repair_copy(int fd, uint32_t index)
{
    if (!mscpd_ra81_check_sectors(SPAN(image.bank), index, SPAN(image.rct))) {
        return fail("donor data conflicts with the committed sector checksums");
    }
    off_t base = table_offset(index);
    if (!transfer(fd, false, image.buffer, sizeof(image.rct), base)) {
        return false;
    }
    uint32_t repaired = 0U;
    for (size_t offset = 0U; offset < sizeof(image.rct); offset += MSCPD_RA81_SECTOR) {
        if (memcmp(image.buffer + offset, image.rct + offset, MSCPD_RA81_SECTOR) == 0) {
            continue;
        }
        if (!transfer(fd, true, image.rct + offset, MSCPD_RA81_SECTOR, base + (off_t)offset)) {
            return false;
        }
        ++repaired;
    }
    if (fsync(fd) != 0) {
        return io_error("sync repaired RCT");
    }
    if (!transfer(fd, false, image.buffer, sizeof(image.rct), base)
        || memcmp(image.buffer, image.rct, sizeof(image.rct)) != 0) {
        return fail("repaired RCT did not verify");
    }
    printf("repaired_copy=%" PRIu32 " repaired_sectors=%" PRIu32 "\n", index + 1U, repaired);
    return true;
}

static bool read_metadata(int fd, struct mscpd_ra81_anchor *a, bool recover)
{
    if (!transfer(fd, false, image.anchor, sizeof(image.anchor), 0)
        || !transfer(fd, false, image.buffer, sizeof(image.anchor), MSCPD_RA81_MIRROR_OFFSET)) {
        return false;
    }
    if (memcmp(image.anchor, image.buffer, sizeof(image.anchor)) != 0) {
        return fail("anchors disagree, cannot establish the committed generation");
    }
    if (!mscpd_ra81_read_anchor(SPAN(image.anchor), a)) {
        return fail("invalid or unsupported anchor");
    }
    if (!transfer(fd, false, image.bank, sizeof(image.bank),
            MSCPD_RA81_BANK_OFFSET + a->bank * MSCPD_RA81_BANK_BYTES)) {
        return false;
    }
    if (!mscpd_ra81_check_bank(SPAN(image.bank), a, &image.forced)) {
        return fail("invalid or uncommitted metadata bank");
    }
    uint32_t good = 0U;
    uint32_t damaged = MSCPD_RA81_COPIES;
    for (uint32_t i = 0U; i < MSCPD_RA81_COPIES; ++i) {
        uint8_t *copy = good == 0U ? image.rct : image.buffer;
        if (!transfer(fd, false, copy, sizeof(image.rct), table_offset(i))) {
            return false;
        }
        if (!mscpd_ra81_check_sectors(SPAN(image.bank), i,
                (struct mscpd_span){copy, sizeof(image.rct)})) {
            if (!recover) {
                fprintf(stderr, "mscpd-ra81: RCT copy %" PRIu32 " failed CRC-32C\n", i + 1U);
                return false;
            }
            if (damaged != MSCPD_RA81_COPIES) {
                return fail("multiple damaged RCT copies");
            }
            damaged = i;
            continue;
        }
        if (good != 0U && memcmp(image.rct, copy, sizeof(image.rct)) != 0) {
            return fail("RCT copies disagree");
        }
        ++good;
    }
    enum mscpd_rct_status status = mscpd_ra81_validate_copy(SPAN(image.rct),
        a->volume_serial, &image.scratch);
    if (status == MSCPD_RCT_RECOVERY_REQUIRED) {
        return fail("interrupted replacement, transaction recovery required");
    }
    if (status != MSCPD_RCT_OK) {
        return fail("inconsistent replacement table");
    }
    if (recover) {
        if (good == MSCPD_RA81_COPIES) {
            puts("repaired_sectors=0");
            return true;
        }
        return good == MSCPD_RA81_COPIES - 1U && repair_copy(fd, damaged);
    }
    image.count = 0U;
    for (uint32_t i = 0U; i < MSCPD_RA81_SPARES; ++i) {
        struct mscpd_rct_descriptor d;
        if (!mscpd_ra81_descriptor_decode(SPAN(image.rct), i, &d)) {
            return fail("invalid replacement descriptor");
        }
        if (d.code == MSCPD_RCT_PRIMARY || d.code == MSCPD_RCT_ALTERNATE) {
            image.mappings[image.count++] = (struct mapping){d.lbn, i};
        }
    }
    qsort(image.mappings, image.count, sizeof(image.mappings[0]), compare_lbn);
    return true;
}

/* Traverse the raw and mapped views together. Never read a superseded sector,
 * even when verifying an export of a damaged image. */
static bool walk_data(int raw, int container, enum operation op)
{
    size_t limit = op == CHECK ? sizeof(image.buffer) / 2U : sizeof(image.buffer);
    size_t next = 0U;
    for (uint32_t lbn = 0U; lbn < MSCPD_RA81_HOST_BLOCKS;) {
        uint32_t end = next < image.count ? image.mappings[next].lbn : MSCPD_RA81_HOST_BLOCKS;
        off_t offset = (off_t)lbn * MSCPD_RA81_SECTOR;
        off_t mapped = MSCPD_RA81_USER_OFFSET + offset;
        size_t bytes = (end - lbn) * MSCPD_RA81_SECTOR;
        if (bytes == 0U) {
            mapped = MSCPD_RA81_SPARE_OFFSET + image.mappings[next++].rbn * MSCPD_RA81_SECTOR;
            bytes = MSCPD_RA81_SECTOR;
        } else if (bytes > limit) {
            bytes = limit;
        }
        bool from_raw = op == IMPORT;
        if (!transfer(from_raw ? raw : container, false, image.buffer, bytes,
                from_raw ? offset : mapped)) {
            return false;
        }
        if (op == CHECK) {
            if (!transfer(raw, false, image.buffer + bytes, bytes, offset)) {
                return false;
            }
            if (memcmp(image.buffer, image.buffer + bytes, bytes) != 0) {
                return fail("data verification failed");
            }
        } else {
            /* Output is a fresh, pre-sized file. Leave all-zero extents sparse. */
            if ((image.buffer[0] != 0U || memcmp(image.buffer, image.buffer + 1U, bytes - 1U) != 0)
                && !transfer(from_raw ? container : raw, true, image.buffer, bytes,
                    from_raw ? mapped : offset)) {
                return false;
            }
        }
        lbn += (uint32_t)(bytes / MSCPD_RA81_SECTOR);
    }
    return true;
}

static bool convert(int src, const char *path, enum operation op, uint64_t serial)
{
    char *dir = strdup(path);
    if (dir == NULL) {
        return io_error("allocate output path");
    }
    char *slash = strrchr(dir, '/');
    const char *name = slash == NULL ? path : path + (slash - dir) + 1;
    if (slash != NULL) {
        *slash = '\0';
    }
    int parent = open(slash == NULL ? "." : (*dir == '\0' ? "/" : dir),
        O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    free(dir);
    if (parent < 0) {
        return io_error("open output directory");
    }

    char temp[64];
    (void)snprintf(temp, sizeof(temp), ".mscpd-ra81-%jd.tmp", (intmax_t)getpid());
    bool ok = false;
    bool remove_temp = true;
    int dst = -1;
    struct stat existing;
    if (*name == '\0' || strcmp(temp, name) == 0
        || fstatat(parent, name, &existing, AT_SYMLINK_NOFOLLOW) == 0) {
        fail("invalid or existing output path");
        goto done;
    }
    if (errno != ENOENT) {
        io_error("inspect output path");
        goto done;
    }
    dst = openat(parent, temp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (dst < 0) {
        io_error("create temporary output");
        goto done;
    }
    if (flock(dst, LOCK_EX | LOCK_NB) < 0) {
        io_error("lock temporary output");
        goto done;
    }
    if (ftruncate(dst, op == IMPORT ? MSCPD_RA81_IMAGE_BYTES : MSCPD_RA81_RAW_BYTES) < 0) {
        io_error("size output");
        goto done;
    }
    int raw = op == IMPORT ? src : dst;
    int container = op == IMPORT ? dst : src;
    if (!walk_data(raw, container, op) || (op == IMPORT && !write_metadata(dst, serial))) {
        goto done;
    }
    if (fsync(dst) < 0) {
        io_error("sync output data");
        goto done;
    }
    if (op == IMPORT) {
        struct mscpd_ra81_anchor a;
        if (!read_metadata(dst, &a, false) || a.volume_serial != serial || image.count != 0U
            || image.forced) {
            fail("import verification failed");
            goto done;
        }
    }
    if (!walk_data(raw, container, CHECK)) {
        goto done;
    }
    struct stat output, entry;
    if (fstat(dst, &output) != 0 || fstatat(parent, temp, &entry, AT_SYMLINK_NOFOLLOW) != 0) {
        remove_temp = false;
        io_error("verify temporary output");
        goto done;
    }
    if (output.st_dev != entry.st_dev || output.st_ino != entry.st_ino) {
        remove_temp = false;
        fail("temporary file was replaced");
        goto done;
    }
    if (output.st_size != (op == IMPORT ? MSCPD_RA81_IMAGE_BYTES : MSCPD_RA81_RAW_BYTES)) {
        fail("temporary output changed");
        goto done;
    }
    if (linkat(parent, temp, parent, name, 0) < 0) {
        io_error("publish without overwriting");
        goto done;
    }
    ok = true;

done:
    if (dst >= 0) {
        if (remove_temp && unlinkat(parent, temp, 0) != 0) {
            ok = io_error("unlink temporary name");
        }
        if (close(dst) != 0) {
            ok = io_error("close output");
        }
        if (fsync(parent) != 0) {
            ok = io_error("sync output directory");
        }
    }
    if (close(parent) != 0) {
        ok = io_error("close output directory");
    }
    return ok;
}

static bool new_serial(uint64_t *serial)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return io_error("open random source");
    }
    size_t done = 0U;
    while (done < sizeof(*serial)) {
        ssize_t n = read(fd, (uint8_t *)serial + done, sizeof(*serial) - done);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            if (n == 0) {
                fail("short read from random source");
            } else {
                io_error("read random source");
            }
            break;
        }
        done += (size_t)n;
    }
    if (close(fd) != 0) {
        return io_error("close random source");
    }
    return done == sizeof(*serial);
}

static int usage(void)
{
    fprintf(stderr, "Usage: mscpd-ra81 import [--serial DECIMAL] RAW IMAGE\n"
        "       mscpd-ra81 check IMAGE\n"
        "       mscpd-ra81 recover IMAGE\n"
        "       mscpd-ra81 export IMAGE RAW\n");
    return 64;
}

int main(int argc, char **argv)
{
    enum operation op;
    struct mscpd_ra81_anchor a = {0};
    int arg = 2;
    if (argc == 3 && strcmp(argv[1], "check") == 0) {
        op = CHECK;
    } else if (argc == 3 && strcmp(argv[1], "recover") == 0) {
        op = RECOVER;
    } else if (argc == 4 && strcmp(argv[1], "export") == 0) {
        op = EXPORT;
    } else if ((argc == 4 || argc == 6) && strcmp(argv[1], "import") == 0) {
        op = IMPORT;
        if (argc == 6) {
            if (strcmp(argv[2], "--serial") != 0 || argv[3][0] == '\0'
                || strspn(argv[3], "0123456789") != strlen(argv[3])) {
                return usage();
            }
            errno = 0;
            uintmax_t value = strtoumax(argv[3], NULL, 10);
            if (errno == ERANGE || value > UINT64_MAX) {
                return usage();
            }
            a.volume_serial = (uint64_t)value;
            arg = 4;
        } else if (!new_serial(&a.volume_serial)) {
            return EXIT_FAILURE;
        }
    } else {
        return usage();
    }
    int fd = open(argv[arg], (op == RECOVER ? O_RDWR : O_RDONLY)
        | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        io_error(argv[arg]);
        return EXIT_FAILURE;
    }
    bool ok = false;
    struct stat st;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        io_error("lock input");
    } else if (fstat(fd, &st) != 0) {
        io_error("stat input");
    } else if (!S_ISREG(st.st_mode)
        || st.st_size != (op == IMPORT ? MSCPD_RA81_RAW_BYTES : MSCPD_RA81_IMAGE_BYTES)) {
        fail("expected a regular file of the exact RA81 size");
    } else if (op == IMPORT) {
        ok = convert(fd, argv[arg + 1], op, a.volume_serial);
    } else if (op == RECOVER) {
        ok = read_metadata(fd, &a, true);
    } else if (read_metadata(fd, &a, false)) {
        if (op == CHECK) {
            printf("serial=%" PRIu64 " generation=%" PRIu64 " mappings=%zu forced_errors=%u\n",
                a.volume_serial, a.generation, image.count, (unsigned int)image.forced);
            ok = true;
        } else if (image.forced) {
            fail("cannot export forced errors to a plain image");
        } else {
            ok = convert(fd, argv[arg + 1], op, a.volume_serial);
        }
    }
    if (close(fd) != 0) {
        ok = io_error("close input");
    }
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
