/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/daemon/storage_worker.h"
#include "mscpd/storage/backend.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* Device backends exist only on Linux; elsewhere they are unsupported. */
#ifdef __linux__
#define DEVICE_ON_REGULAR_FILE MSCPD_STORAGE_INVALID_RANGE
#else
#define DEVICE_ON_REGULAR_FILE MSCPD_STORAGE_UNSUPPORTED
#endif

#define TEST_PATH_SIZE 512U
#define TEST_IMAGE_SIZE 4096U
#define TEST_DIGEST_SIZE 32U
#define TEST_SPARSE_SIZE (UINT64_C(2147483648) + UINT64_C(1024))

static unsigned int checks;
static unsigned int failures;
static unsigned int skips;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
    } \
} while (false)

struct sha256_state {
    uint32_t words[8];
    uint8_t block[64];
    uint64_t bit_count;
    size_t used;
};

struct test_environment {
    char directory[TEST_PATH_SIZE];
    char image[TEST_PATH_SIZE];
    char writable[TEST_PATH_SIZE];
    char fault[TEST_PATH_SIZE];
    char sparse[TEST_PATH_SIZE];
    char zero[TEST_PATH_SIZE];
    char misaligned[TEST_PATH_SIZE];
    char symlink_path[TEST_PATH_SIZE];
    char hardlink_path[TEST_PATH_SIZE];
    char fifo_path[TEST_PATH_SIZE];
    char missing[TEST_PATH_SIZE];
    uint8_t original[TEST_IMAGE_SIZE];
};

struct fault_context {
    size_t pread_limit;
    size_t pwrite_limit;
    unsigned int pread_eintr;
    unsigned int pwrite_eintr;
    uint64_t pread_total;
    uint64_t pwrite_total;
    uint64_t pread_stop_after;
    uint64_t pwrite_stop_after;
    int pread_error;
    int pwrite_error;
    int fstat_error;
    bool pread_zero;
    bool pwrite_zero;
    bool sync_fail;
    unsigned int sync_eintr;
    unsigned int pread_calls;
    unsigned int pwrite_calls;
    unsigned int sync_calls;
    pthread_mutex_t block_mutex;
    pthread_cond_t block_condition;
    bool block_initialized;
    bool block_pread;
    bool pread_entered;
    bool release_pread;
};

struct stop_call {
    struct mscpd_storage_worker *worker;
    enum mscpd_storage_worker_status status;
    int saved_error;
};

static uint32_t rotate_right(uint32_t value, unsigned int count)
{
    return (value >> count) | (value << (32U - count));
}

static void sha256_transform(struct sha256_state *state, const uint8_t block[64])
{
    static const uint32_t constants[64] = {
        UINT32_C(0x428a2f98), UINT32_C(0x71374491), UINT32_C(0xb5c0fbcf), UINT32_C(0xe9b5dba5),
        UINT32_C(0x3956c25b), UINT32_C(0x59f111f1), UINT32_C(0x923f82a4), UINT32_C(0xab1c5ed5),
        UINT32_C(0xd807aa98), UINT32_C(0x12835b01), UINT32_C(0x243185be), UINT32_C(0x550c7dc3),
        UINT32_C(0x72be5d74), UINT32_C(0x80deb1fe), UINT32_C(0x9bdc06a7), UINT32_C(0xc19bf174),
        UINT32_C(0xe49b69c1), UINT32_C(0xefbe4786), UINT32_C(0x0fc19dc6), UINT32_C(0x240ca1cc),
        UINT32_C(0x2de92c6f), UINT32_C(0x4a7484aa), UINT32_C(0x5cb0a9dc), UINT32_C(0x76f988da),
        UINT32_C(0x983e5152), UINT32_C(0xa831c66d), UINT32_C(0xb00327c8), UINT32_C(0xbf597fc7),
        UINT32_C(0xc6e00bf3), UINT32_C(0xd5a79147), UINT32_C(0x06ca6351), UINT32_C(0x14292967),
        UINT32_C(0x27b70a85), UINT32_C(0x2e1b2138), UINT32_C(0x4d2c6dfc), UINT32_C(0x53380d13),
        UINT32_C(0x650a7354), UINT32_C(0x766a0abb), UINT32_C(0x81c2c92e), UINT32_C(0x92722c85),
        UINT32_C(0xa2bfe8a1), UINT32_C(0xa81a664b), UINT32_C(0xc24b8b70), UINT32_C(0xc76c51a3),
        UINT32_C(0xd192e819), UINT32_C(0xd6990624), UINT32_C(0xf40e3585), UINT32_C(0x106aa070),
        UINT32_C(0x19a4c116), UINT32_C(0x1e376c08), UINT32_C(0x2748774c), UINT32_C(0x34b0bcb5),
        UINT32_C(0x391c0cb3), UINT32_C(0x4ed8aa4a), UINT32_C(0x5b9cca4f), UINT32_C(0x682e6ff3),
        UINT32_C(0x748f82ee), UINT32_C(0x78a5636f), UINT32_C(0x84c87814), UINT32_C(0x8cc70208),
        UINT32_C(0x90befffa), UINT32_C(0xa4506ceb), UINT32_C(0xbef9a3f7), UINT32_C(0xc67178f2)
    };
    uint32_t schedule[64];
    uint32_t a = state->words[0];
    uint32_t b = state->words[1];
    uint32_t c = state->words[2];
    uint32_t d = state->words[3];
    uint32_t e = state->words[4];
    uint32_t f = state->words[5];
    uint32_t g = state->words[6];
    uint32_t h = state->words[7];
    size_t index;

    for (index = 0U; index < 16U; ++index) {
        size_t offset = index * 4U;

        schedule[index] = ((uint32_t)block[offset] << 24U)
            | ((uint32_t)block[offset + 1U] << 16U)
            | ((uint32_t)block[offset + 2U] << 8U)
            | (uint32_t)block[offset + 3U];
    }
    for (index = 16U; index < 64U; ++index) {
        uint32_t s0 = rotate_right(schedule[index - 15U], 7U)
            ^ rotate_right(schedule[index - 15U], 18U)
            ^ (schedule[index - 15U] >> 3U);
        uint32_t s1 = rotate_right(schedule[index - 2U], 17U)
            ^ rotate_right(schedule[index - 2U], 19U)
            ^ (schedule[index - 2U] >> 10U);

        schedule[index] = schedule[index - 16U] + s0
            + schedule[index - 7U] + s1;
    }
    for (index = 0U; index < 64U; ++index) {
        uint32_t sum1 = rotate_right(e, 6U) ^ rotate_right(e, 11U) ^ rotate_right(e, 25U);
        uint32_t choice = (e & f) ^ ((~e) & g);
        uint32_t temporary1 = h + sum1 + choice + constants[index] + schedule[index];
        uint32_t sum0 = rotate_right(a, 2U) ^ rotate_right(a, 13U) ^ rotate_right(a, 22U);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temporary2 = sum0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temporary1;
        d = c;
        c = b;
        b = a;
        a = temporary1 + temporary2;
    }
    state->words[0] += a;
    state->words[1] += b;
    state->words[2] += c;
    state->words[3] += d;
    state->words[4] += e;
    state->words[5] += f;
    state->words[6] += g;
    state->words[7] += h;
}

static void sha256_init(struct sha256_state *state)
{
    static const uint32_t initial[8] = {
        UINT32_C(0x6a09e667), UINT32_C(0xbb67ae85), UINT32_C(0x3c6ef372), UINT32_C(0xa54ff53a),
        UINT32_C(0x510e527f), UINT32_C(0x9b05688c), UINT32_C(0x1f83d9ab), UINT32_C(0x5be0cd19)
    };

    memcpy(state->words, initial, sizeof(initial));
    memset(state->block, 0, sizeof(state->block));
    state->bit_count = 0U;
    state->used = 0U;
}

static void sha256_update(struct sha256_state *state, const uint8_t *data, size_t length)
{
    size_t offset = 0U;

    state->bit_count += (uint64_t)length * UINT64_C(8);
    while (offset < length) {
        size_t room = sizeof(state->block) - state->used;
        size_t copy = length - offset < room ? length - offset : room;

        memcpy(state->block + state->used, data + offset, copy);
        state->used += copy;
        offset += copy;
        if (state->used == sizeof(state->block)) {
            sha256_transform(state, state->block);
            state->used = 0U;
        }
    }
}

static void sha256_final(struct sha256_state *state, uint8_t digest[TEST_DIGEST_SIZE])
{
    size_t index;

    state->block[state->used] = 0x80U;
    ++state->used;
    if (state->used > 56U) {
        memset(state->block + state->used, 0, sizeof(state->block) - state->used);
        sha256_transform(state, state->block);
        state->used = 0U;
    }
    memset(state->block + state->used, 0, 56U - state->used);
    for (index = 0U; index < 8U; ++index) {
        state->block[63U - index] = (uint8_t)(state->bit_count >> (index * 8U));
    }
    sha256_transform(state, state->block);
    for (index = 0U; index < 8U; ++index) {
        digest[index * 4U] = (uint8_t)(state->words[index] >> 24U);
        digest[index * 4U + 1U] = (uint8_t)(state->words[index] >> 16U);
        digest[index * 4U + 2U] = (uint8_t)(state->words[index] >> 8U);
        digest[index * 4U + 3U] = (uint8_t)state->words[index];
    }
}

static bool make_path(char output[TEST_PATH_SIZE], const char *directory, const char *name)
{
    int length = snprintf(output, TEST_PATH_SIZE, "%s/%s", directory, name);

    return length >= 0 && (size_t)length < TEST_PATH_SIZE;
}

static bool write_all(int fd, const uint8_t *data, size_t length)
{
    size_t done = 0U;

    while (done < length) {
        ssize_t count = write(fd, data + done, length - done);

        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        done += (size_t)count;
    }
    return true;
}

static bool reset_file(const char *path, const uint8_t *data, size_t length, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    bool ok;

    if (fd < 0) {
        return false;
    }
    ok = write_all(fd, data, length);
    if (close(fd) != 0) {
        ok = false;
    }
    return ok;
}

static bool read_at(const char *path, uint64_t offset, uint8_t *data, size_t length)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    size_t done = 0U;
    bool ok = true;

    if (fd < 0) {
        return false;
    }
    while (done < length) {
        ssize_t count = pread(fd, data + done, length - done, (off_t)(offset + done));

        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            ok = false;
            break;
        }
        done += (size_t)count;
    }
    if (close(fd) != 0) {
        ok = false;
    }
    return ok;
}

static bool sha256_file(const char *path, uint8_t digest[TEST_DIGEST_SIZE])
{
    struct sha256_state state;
    uint8_t buffer[1024];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    bool ok = true;

    if (fd < 0) {
        return false;
    }
    sha256_init(&state);
    for (;;) {
        ssize_t count = read(fd, buffer, sizeof(buffer));

        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0) {
            ok = false;
            break;
        }
        if (count == 0) {
            break;
        }
        sha256_update(&state, buffer, (size_t)count);
    }
    if (close(fd) != 0) {
        ok = false;
    }
    if (ok) {
        sha256_final(&state, digest);
    }
    return ok;
}

static void print_digest(const uint8_t digest[TEST_DIGEST_SIZE])
{
    size_t index;

    for (index = 0U; index < TEST_DIGEST_SIZE; ++index) {
        (void)printf("%02x", (unsigned int)digest[index]);
    }
}

static bool create_sparse_file(const char *path)
{
    uint8_t block[MSCPD_STORAGE_BLOCK_SIZE];
    int fd;
    size_t index;
    bool ok = true;

    for (index = 0U; index < sizeof(block); ++index) {
        block[index] = (uint8_t)(0xa5U ^ (uint8_t)index);
    }
    fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    if (ftruncate(fd, (off_t)TEST_SPARSE_SIZE) != 0
        || pwrite(fd, block, sizeof(block), (off_t)UINT64_C(2147483648)) != (ssize_t)sizeof(block)) {
        ok = false;
    }
    if (close(fd) != 0) {
        ok = false;
    }
    return ok;
}

static bool setup_environment(struct test_environment *environment)
{
    char template_path[] = "/tmp/mscp-storage-XXXXXX";
    int zero_fd;
    size_t index;

    memset(environment, 0, sizeof(*environment));
    if (mkdtemp(template_path) == NULL) {
        return false;
    }
    if (strlen(template_path) >= sizeof(environment->directory)) {
        return false;
    }
    (void)strcpy(environment->directory, template_path);
    if (!make_path(environment->image, environment->directory, "readonly.img")
        || !make_path(environment->writable, environment->directory, "writable.img")
        || !make_path(environment->fault, environment->directory, "fault.img")
        || !make_path(environment->sparse, environment->directory, "sparse.img")
        || !make_path(environment->zero, environment->directory, "zero.img")
        || !make_path(environment->misaligned, environment->directory, "misaligned.img")
        || !make_path(environment->symlink_path, environment->directory, "image-link")
        || !make_path(environment->hardlink_path, environment->directory, "image-hardlink")
        || !make_path(environment->fifo_path, environment->directory, "not-an-image.fifo")
        || !make_path(environment->missing, environment->directory, "missing.img")) {
        return false;
    }
    for (index = 0U; index < sizeof(environment->original); ++index) {
        environment->original[index] = (uint8_t)((index * 37U + 11U) & 0xffU);
    }
    if (!reset_file(environment->image, environment->original, sizeof(environment->original), 0600)
        || !reset_file(environment->writable, environment->original, sizeof(environment->original), 0600)
        || !reset_file(environment->fault, environment->original, sizeof(environment->original), 0600)
        || !reset_file(environment->misaligned, environment->original, 513U, 0600)
        || create_sparse_file(environment->sparse) == false) {
        return false;
    }
    zero_fd = open(environment->zero, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (zero_fd < 0 || close(zero_fd) != 0) {
        return false;
    }
    if (symlink(environment->image, environment->symlink_path) != 0
        || link(environment->image, environment->hardlink_path) != 0
        || mkfifo(environment->fifo_path, 0600) != 0) {
        return false;
    }
    return true;
}

static void cleanup_environment(const struct test_environment *environment)
{
    (void)unlink(environment->fifo_path);
    (void)unlink(environment->hardlink_path);
    (void)unlink(environment->symlink_path);
    (void)unlink(environment->zero);
    (void)unlink(environment->misaligned);
    (void)unlink(environment->sparse);
    (void)unlink(environment->fault);
    (void)unlink(environment->writable);
    (void)unlink(environment->image);
    (void)rmdir(environment->directory);
}

static ssize_t fault_pread(
    void *opaque,
    int fd,
    void *buffer,
    size_t length,
    off_t offset
)
{
    struct fault_context *context = opaque;
    ssize_t count;

    ++context->pread_calls;
    if (context->block_pread) {
        (void)pthread_mutex_lock(&context->block_mutex);
        context->pread_entered = true;
        (void)pthread_cond_broadcast(&context->block_condition);
        while (!context->release_pread) {
            (void)pthread_cond_wait(&context->block_condition, &context->block_mutex);
        }
        (void)pthread_mutex_unlock(&context->block_mutex);
    }
    if (context->pread_eintr != 0U) {
        --context->pread_eintr;
        errno = EINTR;
        return -1;
    }
    if (context->pread_error != 0 && context->pread_total >= context->pread_stop_after) {
        errno = context->pread_error;
        return -1;
    }
    if (context->pread_zero && context->pread_total >= context->pread_stop_after) {
        return 0;
    }
    if (context->pread_limit != 0U && length > context->pread_limit) {
        length = context->pread_limit;
    }
    count = pread(fd, buffer, length, offset);
    if (count > 0) {
        context->pread_total += (uint64_t)count;
    }
    return count;
}

static ssize_t fault_pwrite(
    void *opaque,
    int fd,
    const void *buffer,
    size_t length,
    off_t offset
)
{
    struct fault_context *context = opaque;
    ssize_t count;

    ++context->pwrite_calls;
    if (context->pwrite_eintr != 0U) {
        --context->pwrite_eintr;
        errno = EINTR;
        return -1;
    }
    if (context->pwrite_error != 0 && context->pwrite_total >= context->pwrite_stop_after) {
        errno = context->pwrite_error;
        return -1;
    }
    if (context->pwrite_zero && context->pwrite_total >= context->pwrite_stop_after) {
        return 0;
    }
    if (context->pwrite_limit != 0U && length > context->pwrite_limit) {
        length = context->pwrite_limit;
    }
    count = pwrite(fd, buffer, length, offset);
    if (count > 0) {
        context->pwrite_total += (uint64_t)count;
    }
    return count;
}

static int fault_fdatasync(void *opaque, int fd)
{
    struct fault_context *context = opaque;

    ++context->sync_calls;
    if (context->sync_eintr != 0U) {
        --context->sync_eintr;
        errno = EINTR;
        return -1;
    }
    if (context->sync_fail) {
        errno = EIO;
        return -1;
    }
    return fdatasync(fd);
}

static int fault_fstat(void *opaque, int fd, struct stat *status)
{
    struct fault_context *context = opaque;

    if (context->fstat_error != 0) {
        errno = context->fstat_error;
        return -1;
    }
    return fstat(fd, status);
}

static const struct mscpd_storage_io_ops fault_ops = {
    fault_pread,
    fault_pwrite,
    fault_fdatasync,
    fault_fstat
};

static void fault_context_init(struct fault_context *context, bool blocking)
{
    memset(context, 0, sizeof(*context));
    if (blocking) {
        CHECK(pthread_mutex_init(&context->block_mutex, NULL) == 0);
        CHECK(pthread_cond_init(&context->block_condition, NULL) == 0);
        context->block_initialized = true;
        context->block_pread = true;
    }
}

static void fault_context_destroy(struct fault_context *context)
{
    if (context->block_initialized) {
        CHECK(pthread_cond_destroy(&context->block_condition) == 0);
        CHECK(pthread_mutex_destroy(&context->block_mutex) == 0);
        context->block_initialized = false;
    }
}

static bool wait_for_blocked_read(struct fault_context *context)
{
    struct timespec deadline;
    int error = 0;

    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) {
        return false;
    }
    deadline.tv_sec += 5;
    (void)pthread_mutex_lock(&context->block_mutex);
    while (!context->pread_entered && error == 0) {
        error = pthread_cond_timedwait(&context->block_condition, &context->block_mutex, &deadline);
    }
    (void)pthread_mutex_unlock(&context->block_mutex);
    return context->pread_entered;
}

static void release_blocked_read(struct fault_context *context)
{
    (void)pthread_mutex_lock(&context->block_mutex);
    context->release_pread = true;
    (void)pthread_cond_broadcast(&context->block_condition);
    (void)pthread_mutex_unlock(&context->block_mutex);
}

static bool wait_for_completion(struct mscpd_storage_worker *worker)
{
    struct pollfd descriptor = {
        mscpd_storage_worker_notification_fd(worker),
        POLLIN,
        0
    };
    int result;

    do {
        result = poll(&descriptor, 1U, 5000);
    } while (result < 0 && errno == EINTR);
    return result == 1 && (descriptor.revents & POLLIN) != 0;
}

static void *stop_worker_thread(void *opaque)
{
    struct stop_call *call = opaque;

    call->status = mscpd_storage_worker_stop(call->worker, &call->saved_error);
    return NULL;
}

static void test_sha256(void)
{
    static const uint8_t expected[TEST_DIGEST_SIZE] = {
        0xbaU, 0x78U, 0x16U, 0xbfU, 0x8fU, 0x01U, 0xcfU, 0xeaU,
        0x41U, 0x41U, 0x40U, 0xdeU, 0x5dU, 0xaeU, 0x22U, 0x23U,
        0xb0U, 0x03U, 0x61U, 0xa3U, 0x96U, 0x17U, 0x7aU, 0x9cU,
        0xb4U, 0x10U, 0xffU, 0x61U, 0xf2U, 0x00U, 0x15U, 0xadU
    };
    struct sha256_state state;
    uint8_t actual[TEST_DIGEST_SIZE];

    sha256_init(&state);
    sha256_update(&state, (const uint8_t *)"abc", 3U);
    sha256_final(&state, actual);
    CHECK(memcmp(actual, expected, sizeof(expected)) == 0);
}

static void test_backend_contract(const struct test_environment *environment)
{
    struct mscpd_storage_config config = {
        .type = MSCPD_STORAGE_BACKEND_FILE_IMAGE,
        .path = environment->image,
        .mode = MSCPD_STORAGE_READ_ONLY,
        .block_size = MSCPD_STORAGE_BLOCK_SIZE
    };
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_info image_info;
    struct mscpd_storage_info hardlink_info;
    struct mscpd_storage_info other_info;
    struct mscpd_storage_result result;

    result = mscpd_storage_open_config(&config, &storage);
    CHECK(result.status == MSCPD_STORAGE_OK && storage != NULL);
    if (storage == NULL) {
        return;
    }
    CHECK(mscpd_storage_info(storage, &image_info).status == MSCPD_STORAGE_OK);
    CHECK(image_info.type == MSCPD_STORAGE_BACKEND_FILE_IMAGE);
    CHECK(image_info.media_type == MSCPD_STORAGE_MEDIA_FIXED);
    CHECK(image_info.identity.type == MSCPD_STORAGE_IDENTITY_FILE_OBJECT);
    CHECK((image_info.capabilities & MSCPD_STORAGE_CAP_READ) != 0U);
    CHECK((image_info.capabilities & (MSCPD_STORAGE_CAP_WRITE
        | MSCPD_STORAGE_CAP_SYNCHRONIZE)) == 0U);
    CHECK(strcmp(mscpd_storage_backend_type_name(image_info.type),
        "file-image") == 0);
    CHECK(strcmp(mscpd_storage_media_type_name(image_info.media_type),
        "fixed") == 0);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    config.path = environment->hardlink_path;
    CHECK(mscpd_storage_open_config(&config, &storage).status == MSCPD_STORAGE_OK);
    CHECK(storage != NULL);
    if (storage != NULL) {
        CHECK(mscpd_storage_info(storage, &hardlink_info).status == MSCPD_STORAGE_OK);
        CHECK(mscpd_storage_same_identity(&image_info, &hardlink_info));
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }
    config.path = environment->writable;
    config.mode = MSCPD_STORAGE_READ_WRITE;
    CHECK(mscpd_storage_open_config(&config, &storage).status == MSCPD_STORAGE_OK);
    CHECK(storage != NULL);
    if (storage != NULL) {
        CHECK(mscpd_storage_info(storage, &other_info).status == MSCPD_STORAGE_OK);
        CHECK(!mscpd_storage_same_identity(&image_info, &other_info));
        CHECK((other_info.capabilities & (MSCPD_STORAGE_CAP_READ
            | MSCPD_STORAGE_CAP_WRITE | MSCPD_STORAGE_CAP_SYNCHRONIZE))
            == (MSCPD_STORAGE_CAP_READ | MSCPD_STORAGE_CAP_WRITE
                | MSCPD_STORAGE_CAP_SYNCHRONIZE));
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }
    config.path = environment->image;
    config.mode = MSCPD_STORAGE_READ_ONLY;
    config.type = MSCPD_STORAGE_BACKEND_BLOCK_DEVICE;
    result = mscpd_storage_open_config(&config, &storage);
    CHECK(result.status == DEVICE_ON_REGULAR_FILE && storage == NULL);
    config.type = MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE;
    CHECK(mscpd_storage_open_config(&config, &storage).status
        == DEVICE_ON_REGULAR_FILE);
    config.type = (enum mscpd_storage_backend_type)99;
    CHECK(mscpd_storage_open_config(&config, &storage).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(strcmp(mscpd_storage_status_name(MSCPD_STORAGE_UNSUPPORTED),
        "unsupported") == 0);
    CHECK(!mscpd_storage_same_identity(NULL, &image_info));
}

static void test_open_and_read_only(struct test_environment *environment, uint8_t digest[32])
{
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage *second = NULL;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    uint8_t block[MSCPD_STORAGE_BLOCK_SIZE + 1U];
    uint8_t before[TEST_DIGEST_SIZE];
    uint8_t after[TEST_DIGEST_SIZE];

    CHECK(mscpd_storage_open(NULL, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_open("relative.img", MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage).status
        == MSCPD_STORAGE_INVALID_RANGE);
    result = mscpd_storage_open(
        environment->missing, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    );
    CHECK(result.status == MSCPD_STORAGE_IO && result.saved_errno == ENOENT);
    CHECK(mscpd_storage_open(
        environment->directory, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    ).status == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_open(
        environment->symlink_path, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    ).status == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_open(
        environment->fifo_path, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    ).status == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_open(
        environment->zero, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    ).status == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_open(
        environment->misaligned, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    ).status == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_open(
        environment->image, MSCPD_STORAGE_READ_ONLY, 576U, &storage
    ).status == MSCPD_STORAGE_INVALID_RANGE);

    CHECK(sha256_file(environment->image, before));
    result = mscpd_storage_open(
        environment->image, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    );
    CHECK(result.status == MSCPD_STORAGE_OK && storage != NULL);
    if (storage == NULL) {
        return;
    }
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.size == TEST_IMAGE_SIZE && info.block_count == 8U && info.maximum_lbn == 7U);
    CHECK(info.block_size == MSCPD_STORAGE_BLOCK_SIZE && info.mode == MSCPD_STORAGE_READ_ONLY);
    result = mscpd_storage_open(
        environment->hardlink_path, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &second
    );
    CHECK(result.status == MSCPD_STORAGE_LOCKED && second == NULL);
    result = mscpd_storage_open(
        environment->image, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &second
    );
    CHECK(result.status == MSCPD_STORAGE_LOCKED && second == NULL);

    memset(block, 0, sizeof(block));
    result = mscpd_storage_read_exact(storage, 0U, block, MSCPD_STORAGE_BLOCK_SIZE);
    CHECK(result.status == MSCPD_STORAGE_OK && result.bytes_transferred == MSCPD_STORAGE_BLOCK_SIZE);
    CHECK(memcmp(block, environment->original, MSCPD_STORAGE_BLOCK_SIZE) == 0);
    memset(block, 0, sizeof(block));
    result = mscpd_storage_read_exact(
        storage,
        TEST_IMAGE_SIZE - MSCPD_STORAGE_BLOCK_SIZE,
        block + 1U,
        MSCPD_STORAGE_BLOCK_SIZE
    );
    CHECK(result.status == MSCPD_STORAGE_OK);
    CHECK(memcmp(
        block + 1U,
        environment->original + TEST_IMAGE_SIZE - MSCPD_STORAGE_BLOCK_SIZE,
        MSCPD_STORAGE_BLOCK_SIZE
    ) == 0);
    CHECK(mscpd_storage_read_exact(storage, TEST_IMAGE_SIZE, block, 1U).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_read_exact(storage, TEST_IMAGE_SIZE + 1U, NULL, 0U).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_read_exact(storage, TEST_IMAGE_SIZE, NULL, 0U).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_read_exact(storage, 0U, block, MSCPD_STORAGE_MAX_TRANSFER + 1U).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_read_exact(storage, 0U, NULL, 1U).status == MSCPD_STORAGE_INTERNAL);
    CHECK(mscpd_storage_write_exact(storage, 0U, block, 1U).status
        == MSCPD_STORAGE_READ_ONLY_ERROR);
    CHECK(mscpd_storage_sync(storage).status == MSCPD_STORAGE_READ_ONLY_ERROR);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK && storage == NULL);
    CHECK(sha256_file(environment->image, after));
    CHECK(memcmp(before, after, sizeof(before)) == 0);
    memcpy(digest, after, sizeof(after));
}

static void test_permissions(const struct test_environment *environment)
{
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_result result;

    CHECK(chmod(environment->writable, 0444) == 0);
    result = mscpd_storage_open(
        environment->writable,
        MSCPD_STORAGE_READ_WRITE,
        MSCPD_STORAGE_BLOCK_SIZE,
        &storage
    );
    if (geteuid() == 0) {
        ++skips;
        if (result.status == MSCPD_STORAGE_OK) {
            CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
        }
    } else {
        CHECK(result.status == MSCPD_STORAGE_IO);
        CHECK(result.saved_errno == EACCES || result.saved_errno == EPERM);
        CHECK(storage == NULL);
    }
    CHECK(chmod(environment->writable, 0600) == 0);
}

static void test_writable_and_changed(struct test_environment *environment)
{
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_result result;
    uint8_t replacement[17];
    uint8_t actual[17];
    int raw_fd;

    memset(replacement, 0xd3, sizeof(replacement));
    CHECK(reset_file(environment->writable, environment->original, sizeof(environment->original), 0600));
    result = mscpd_storage_open(
        environment->writable, MSCPD_STORAGE_READ_WRITE, MSCPD_STORAGE_BLOCK_SIZE, &storage
    );
    CHECK(result.status == MSCPD_STORAGE_OK && storage != NULL);
    if (storage == NULL) {
        return;
    }
    result = mscpd_storage_write_sync(storage, 100U, replacement, sizeof(replacement));
    CHECK(result.status == MSCPD_STORAGE_OK && result.bytes_transferred == sizeof(replacement));
    CHECK(read_at(environment->writable, 100U, actual, sizeof(actual)));
    CHECK(memcmp(actual, replacement, sizeof(actual)) == 0);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    CHECK(reset_file(environment->writable, environment->original, sizeof(environment->original), 0600));
    CHECK(mscpd_storage_open(
        environment->writable, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    ).status == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    raw_fd = open(environment->writable, O_RDWR | O_CLOEXEC);
    CHECK(raw_fd >= 0);
    if (raw_fd >= 0) {
        CHECK(ftruncate(raw_fd, (off_t)(TEST_IMAGE_SIZE - MSCPD_STORAGE_BLOCK_SIZE)) == 0);
        CHECK(close(raw_fd) == 0);
    }
    result = mscpd_storage_read_exact(storage, 0U, actual, sizeof(actual));
    CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED && result.bytes_transferred == 0U);
    CHECK(mscpd_storage_read_exact(storage, 0U, actual, sizeof(actual)).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(reset_file(environment->writable, environment->original, sizeof(environment->original), 0600));
}

static struct mscpd_storage *open_fault_storage(
    const struct test_environment *environment,
    enum mscpd_storage_mode mode,
    struct fault_context *context
)
{
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_result result = mscpd_storage_open_with_io(
        environment->fault,
        mode,
        MSCPD_STORAGE_BLOCK_SIZE,
        &fault_ops,
        context,
        &storage
    );

    CHECK(result.status == MSCPD_STORAGE_OK && storage != NULL);
    return storage;
}

static void test_fault_injection(struct test_environment *environment)
{
    struct fault_context context;
    struct mscpd_storage *storage;
    struct mscpd_storage_result result;
    uint8_t buffer[64];
    uint8_t replacement[32];
    uint8_t actual[32];

    memset(replacement, 0xe1, sizeof(replacement));

    fault_context_init(&context, false);
    context.pread_eintr = 2U;
    context.pread_limit = 7U;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_ONLY, &context);
    if (storage != NULL) {
        memset(buffer, 0, sizeof(buffer));
        result = mscpd_storage_read_exact(storage, 19U, buffer + 1U, 31U);
        CHECK(result.status == MSCPD_STORAGE_OK && result.bytes_transferred == 31U);
        CHECK(context.pread_calls >= 7U);
        CHECK(memcmp(buffer + 1U, environment->original + 19U, 31U) == 0);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    fault_context_init(&context, false);
    context.pread_limit = 8U;
    context.pread_stop_after = 8U;
    context.pread_zero = true;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_ONLY, &context);
    if (storage != NULL) {
        memset(buffer, 0xa5, sizeof(buffer));
        result = mscpd_storage_read_exact(storage, 0U, buffer, 32U);
        CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED && result.bytes_transferred == 8U);
        CHECK(memcmp(buffer, environment->original, 8U) == 0);
        CHECK(buffer[8] == 0xa5U && buffer[31] == 0xa5U);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    fault_context_init(&context, false);
    context.pread_limit = 8U;
    context.pread_stop_after = 8U;
    context.pread_error = EIO;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_ONLY, &context);
    if (storage != NULL) {
        memset(buffer, 0x5a, sizeof(buffer));
        result = mscpd_storage_read_exact(storage, 0U, buffer, 32U);
        CHECK(result.status == MSCPD_STORAGE_IO && result.saved_errno == EIO);
        CHECK(result.bytes_transferred == 8U);
        CHECK(memcmp(buffer, environment->original, 8U) == 0 && buffer[8] == 0x5aU);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    CHECK(reset_file(environment->fault, environment->original, sizeof(environment->original), 0600));
    fault_context_init(&context, false);
    context.pwrite_eintr = 2U;
    context.pwrite_limit = 7U;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_WRITE, &context);
    if (storage != NULL) {
        result = mscpd_storage_write_exact(storage, 33U, replacement, sizeof(replacement));
        CHECK(result.status == MSCPD_STORAGE_OK && result.bytes_transferred == sizeof(replacement));
        CHECK(context.pwrite_calls >= 7U);
        CHECK(read_at(environment->fault, 33U, actual, sizeof(actual)));
        CHECK(memcmp(actual, replacement, sizeof(actual)) == 0);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    CHECK(reset_file(environment->fault, environment->original, sizeof(environment->original), 0600));
    fault_context_init(&context, false);
    context.pwrite_limit = 8U;
    context.pwrite_stop_after = 8U;
    context.pwrite_error = ENOSPC;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_WRITE, &context);
    if (storage != NULL) {
        result = mscpd_storage_write_exact(storage, 0U, replacement, sizeof(replacement));
        CHECK(result.status == MSCPD_STORAGE_NO_SPACE && result.saved_errno == ENOSPC);
        CHECK(result.bytes_transferred == 8U);
        CHECK(read_at(environment->fault, 0U, actual, sizeof(actual)));
        CHECK(memcmp(actual, replacement, 8U) == 0);
        CHECK(memcmp(actual + 8U, environment->original + 8U, sizeof(actual) - 8U) == 0);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    CHECK(reset_file(environment->fault, environment->original, sizeof(environment->original), 0600));
    fault_context_init(&context, false);
    context.pwrite_limit = 8U;
    context.pwrite_stop_after = 8U;
    context.pwrite_error = EIO;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_WRITE, &context);
    if (storage != NULL) {
        result = mscpd_storage_write_exact(storage, 0U, replacement, sizeof(replacement));
        CHECK(result.status == MSCPD_STORAGE_IO && result.saved_errno == EIO);
        CHECK(result.bytes_transferred == 8U);
        CHECK(read_at(environment->fault, 0U, actual, sizeof(actual)));
        CHECK(memcmp(actual, replacement, 8U) == 0);
        CHECK(memcmp(actual + 8U, environment->original + 8U, sizeof(actual) - 8U) == 0);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    CHECK(reset_file(environment->fault, environment->original, sizeof(environment->original), 0600));
    fault_context_init(&context, false);
    context.pwrite_limit = 8U;
    context.pwrite_stop_after = 8U;
    context.pwrite_zero = true;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_WRITE, &context);
    if (storage != NULL) {
        result = mscpd_storage_write_exact(storage, 0U, replacement, sizeof(replacement));
        CHECK(result.status == MSCPD_STORAGE_IO && result.saved_errno == 0);
        CHECK(result.bytes_transferred == 8U);
        CHECK(read_at(environment->fault, 0U, actual, sizeof(actual)));
        CHECK(memcmp(actual, replacement, 8U) == 0);
        CHECK(memcmp(actual + 8U, environment->original + 8U, sizeof(actual) - 8U) == 0);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    CHECK(reset_file(environment->fault, environment->original, sizeof(environment->original), 0600));
    fault_context_init(&context, false);
    context.sync_eintr = 2U;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_WRITE, &context);
    if (storage != NULL) {
        result = mscpd_storage_sync(storage);
        CHECK(result.status == MSCPD_STORAGE_OK && context.sync_calls == 3U);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    fault_context_init(&context, false);
    context.sync_fail = true;
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_WRITE, &context);
    if (storage != NULL) {
        result = mscpd_storage_write_sync(storage, 64U, replacement, sizeof(replacement));
        CHECK(result.status == MSCPD_STORAGE_SYNC_FAILED && result.saved_errno == EIO);
        CHECK(result.bytes_transferred == sizeof(replacement) && context.sync_calls == 1U);
        CHECK(read_at(environment->fault, 64U, actual, sizeof(actual)));
        CHECK(memcmp(actual, replacement, sizeof(actual)) == 0);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }

    fault_context_init(&context, false);
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_ONLY, &context);
    if (storage != NULL) {
        context.fstat_error = EIO;
        result = mscpd_storage_read_exact(storage, 0U, buffer, 1U);
        CHECK(result.status == MSCPD_STORAGE_IO && result.saved_errno == EIO);
        CHECK(result.bytes_transferred == 0U);
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    }
}

static void test_sparse_boundary(const struct test_environment *environment)
{
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    uint8_t expected[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t actual[MSCPD_STORAGE_BLOCK_SIZE];
    struct stat before;
    struct stat after;
    size_t index;

    for (index = 0U; index < sizeof(expected); ++index) {
        expected[index] = (uint8_t)(0xa5U ^ (uint8_t)index);
    }
    CHECK(stat(environment->sparse, &before) == 0);
    result = mscpd_storage_open(
        environment->sparse, MSCPD_STORAGE_READ_ONLY, MSCPD_STORAGE_BLOCK_SIZE, &storage
    );
    CHECK(result.status == MSCPD_STORAGE_OK && storage != NULL);
    if (storage == NULL) {
        return;
    }
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.size == TEST_SPARSE_SIZE);
    CHECK(info.block_count == TEST_SPARSE_SIZE / MSCPD_STORAGE_BLOCK_SIZE);
    memset(actual, 0, sizeof(actual));
    result = mscpd_storage_read_exact(
        storage, UINT64_C(2147483648), actual, MSCPD_STORAGE_BLOCK_SIZE
    );
    CHECK(result.status == MSCPD_STORAGE_OK && result.bytes_transferred == sizeof(actual));
    CHECK(memcmp(actual, expected, sizeof(actual)) == 0);
    memset(actual, 0xa5, sizeof(actual));
    result = mscpd_storage_read_exact(
        storage, TEST_SPARSE_SIZE - MSCPD_STORAGE_BLOCK_SIZE, actual, MSCPD_STORAGE_BLOCK_SIZE
    );
    CHECK(result.status == MSCPD_STORAGE_OK);
    for (index = 0U; index < sizeof(actual); ++index) {
        CHECK(actual[index] == 0U);
    }
    CHECK(mscpd_storage_read_exact(storage, TEST_SPARSE_SIZE, actual, 1U).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(stat(environment->sparse, &after) == 0);
    CHECK(before.st_size == after.st_size && before.st_blocks == after.st_blocks);
}

static struct mscpd_storage_generation generation(uint64_t value)
{
    const struct mscpd_storage_generation result = {
        value,
        value + 1U,
        value + 2U,
        value + 3U
    };
    return result;
}

static void test_worker_queue(struct test_environment *environment)
{
    struct fault_context context;
    struct mscpd_storage *storage;
    struct mscpd_storage_worker *worker = NULL;
    struct mscpd_storage_worker_info info;
    struct mscpd_storage_completion completion;
    struct mscpd_storage_generation current;
    uint8_t first[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t second[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t third[MSCPD_STORAGE_BLOCK_SIZE];
    struct mscpd_storage_job job1 = {1U, {1U, 2U, 3U, 4U}, NULL,
        MSCPD_STORAGE_JOB_READ, 0U, first, sizeof(first)};
    struct mscpd_storage_job job2 = {2U, {1U, 2U, 3U, 5U}, NULL,
        MSCPD_STORAGE_JOB_READ, 512U, second, sizeof(second)};
    struct mscpd_storage_job job3 = {3U, {1U, 2U, 3U, 6U}, NULL,
        MSCPD_STORAGE_JOB_READ, 1024U, third, sizeof(third)};
    int saved_error = 0;

    memset(first, 0xa5, sizeof(first));
    memset(second, 0xa5, sizeof(second));
    memset(third, 0xa5, sizeof(third));
    CHECK(reset_file(
        environment->fault,
        environment->original,
        sizeof(environment->original),
        0600
    ));
    fault_context_init(&context, true);
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_ONLY, &context);
    if (storage == NULL) {
        fault_context_destroy(&context);
        return;
    }
    job1.storage = storage;
    job2.storage = storage;
    job3.storage = storage;
    CHECK(mscpd_storage_worker_start(NULL, 2U, &worker, &saved_error)
        == MSCPD_STORAGE_WORKER_INVALID && worker == NULL);
    CHECK(mscpd_storage_worker_start(storage, 2U, &worker, &saved_error)
        == MSCPD_STORAGE_WORKER_OK);
    if (worker == NULL) {
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
        fault_context_destroy(&context);
        return;
    }
    CHECK(mscpd_storage_worker_submit(worker, &job1) == MSCPD_STORAGE_WORKER_OK);
    CHECK(wait_for_blocked_read(&context));
    CHECK(mscpd_storage_worker_submit(worker, &job2) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_worker_submit(worker, &job3) == MSCPD_STORAGE_WORKER_FULL);
    CHECK(mscpd_storage_worker_get_info(worker, &info) == MSCPD_STORAGE_WORKER_OK);
    CHECK(info.capacity == 2U && info.outstanding == 2U && info.queued == 1U && info.running);
    CHECK(info.queue_high_water >= 1U && info.queue_high_water <= info.capacity);
    CHECK(mscpd_storage_worker_cancel_queued(worker, job2.local_id, &job2.generation)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(wait_for_completion(worker));
    CHECK(mscpd_storage_worker_take_completion(worker, &completion)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(completion.job.local_id == 2U && completion.result.status == MSCPD_STORAGE_CANCELLED);
    CHECK(second[0] == 0xa5U && second[sizeof(second) - 1U] == 0xa5U);
    current = completion.job.generation;
    ++current.request;
    CHECK(!mscpd_storage_generation_equal(&completion.job.generation, &current));

    release_blocked_read(&context);
    CHECK(wait_for_completion(worker));
    CHECK(mscpd_storage_worker_take_completion(worker, &completion)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(completion.job.local_id == 1U && completion.result.status == MSCPD_STORAGE_OK);
    CHECK(memcmp(first, environment->original, sizeof(first)) == 0);
    CHECK(mscpd_storage_worker_stop(worker, &saved_error) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_worker_submit(worker, &job3) == MSCPD_STORAGE_WORKER_STOPPED);
    CHECK(mscpd_storage_worker_take_completion(worker, &completion)
        == MSCPD_STORAGE_WORKER_STOPPED);
    CHECK(mscpd_storage_worker_destroy(&worker) == MSCPD_STORAGE_WORKER_OK && worker == NULL);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    fault_context_destroy(&context);
}

static void test_worker_fifo(struct test_environment *environment)
{
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_worker *worker = NULL;
    struct mscpd_storage_completion completion;
    uint8_t buffers[3][16];
    uint8_t actual[16];
    uint64_t ids[3] = {10U, 11U, 12U};
    size_t index;
    int saved_error = 0;

    CHECK(reset_file(environment->writable, environment->original, sizeof(environment->original), 0600));
    CHECK(mscpd_storage_open(
        environment->writable, MSCPD_STORAGE_READ_WRITE, MSCPD_STORAGE_BLOCK_SIZE, &storage
    ).status == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    CHECK(mscpd_storage_worker_start(storage, 3U, &worker, &saved_error)
        == MSCPD_STORAGE_WORKER_OK);
    if (worker == NULL) {
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
        return;
    }
    for (index = 0U; index < 3U; ++index) {
        struct mscpd_storage_job job;

        memset(buffers[index], (int)(0x31U + (unsigned int)index), sizeof(buffers[index]));
        job.local_id = ids[index];
        job.generation = generation(ids[index]);
        job.storage = storage;
        job.operation = MSCPD_STORAGE_JOB_WRITE_SYNC;
        job.offset = 128U + (uint64_t)index * 32U;
        job.buffer = buffers[index];
        job.length = sizeof(buffers[index]);
        CHECK(mscpd_storage_worker_submit(worker, &job) == MSCPD_STORAGE_WORKER_OK);
    }
    for (index = 0U; index < 3U; ++index) {
        CHECK(wait_for_completion(worker));
        CHECK(mscpd_storage_worker_take_completion(worker, &completion)
            == MSCPD_STORAGE_WORKER_OK);
        CHECK(completion.job.local_id == ids[index]);
        CHECK(completion.result.status == MSCPD_STORAGE_OK);
        CHECK(read_at(environment->writable, completion.job.offset, actual, sizeof(actual)));
        CHECK(memcmp(actual, buffers[index], sizeof(actual)) == 0);
    }
    CHECK(mscpd_storage_worker_stop(worker, &saved_error) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_worker_destroy(&worker) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
}

static void test_worker_shutdown(struct test_environment *environment)
{
    struct fault_context context;
    struct mscpd_storage *storage;
    struct mscpd_storage_worker *worker = NULL;
    struct mscpd_storage_worker_info info;
    struct mscpd_storage_completion completions[3];
    struct stop_call stop_call;
    pthread_t stopper;
    uint8_t buffers[3][MSCPD_STORAGE_BLOCK_SIZE];
    size_t index;
    int saved_error = 0;

    memset(buffers, 0x5a, sizeof(buffers));
    fault_context_init(&context, true);
    storage = open_fault_storage(environment, MSCPD_STORAGE_READ_ONLY, &context);
    if (storage == NULL) {
        fault_context_destroy(&context);
        return;
    }
    CHECK(mscpd_storage_worker_start(storage, 3U, &worker, &saved_error)
        == MSCPD_STORAGE_WORKER_OK);
    if (worker == NULL) {
        CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
        fault_context_destroy(&context);
        return;
    }
    for (index = 0U; index < 3U; ++index) {
        struct mscpd_storage_job job = {
            20U + index,
            {7U, 8U, 9U, 10U + index},
            storage,
            MSCPD_STORAGE_JOB_READ,
            (uint64_t)index * MSCPD_STORAGE_BLOCK_SIZE,
            buffers[index],
            sizeof(buffers[index])
        };

        CHECK(mscpd_storage_worker_submit(worker, &job) == MSCPD_STORAGE_WORKER_OK);
        if (index == 0U) {
            CHECK(wait_for_blocked_read(&context));
        }
    }
    stop_call.worker = worker;
    stop_call.status = MSCPD_STORAGE_WORKER_INTERNAL;
    stop_call.saved_error = 0;
    CHECK(pthread_create(&stopper, NULL, stop_worker_thread, &stop_call) == 0);
    for (index = 0U; index < 1000U; ++index) {
        struct timespec delay = {0, 1000000L};

        CHECK(mscpd_storage_worker_get_info(worker, &info) == MSCPD_STORAGE_WORKER_OK);
        if (!info.accepting) {
            break;
        }
        (void)nanosleep(&delay, NULL);
    }
    CHECK(!info.accepting);
    release_blocked_read(&context);
    CHECK(pthread_join(stopper, NULL) == 0);
    CHECK(stop_call.status == MSCPD_STORAGE_WORKER_OK && stop_call.saved_error == 0);
    for (index = 0U; index < 3U; ++index) {
        CHECK(wait_for_completion(worker));
        CHECK(mscpd_storage_worker_take_completion(worker, &completions[index])
            == MSCPD_STORAGE_WORKER_OK);
    }
    CHECK(completions[0].job.local_id == 20U
        && completions[0].result.status == MSCPD_STORAGE_OK);
    CHECK(completions[1].job.local_id == 21U
        && completions[1].result.status == MSCPD_STORAGE_CANCELLED);
    CHECK(completions[2].job.local_id == 22U
        && completions[2].result.status == MSCPD_STORAGE_CANCELLED);
    CHECK(memcmp(buffers[0], environment->original, sizeof(buffers[0])) == 0);
    CHECK(buffers[1][0] == 0x5aU && buffers[2][sizeof(buffers[2]) - 1U] == 0x5aU);
    CHECK(mscpd_storage_worker_destroy(&worker) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    fault_context_destroy(&context);
}

static void test_worker_backend_lanes(struct test_environment *environment)
{
    struct fault_context context;
    struct mscpd_storage *first = NULL;
    struct mscpd_storage *second = NULL;
    struct mscpd_storage_worker *first_worker = NULL;
    struct mscpd_storage_worker *second_worker = NULL;
    struct mscpd_storage_completion completion;
    struct mscpd_storage_job jobs[2];
    struct pollfd blocked_descriptor;
    uint8_t first_buffer[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t second_buffer[MSCPD_STORAGE_BLOCK_SIZE];
    int saved_error = 0;

    CHECK(reset_file(environment->writable, environment->original,
        sizeof(environment->original), 0600));
    CHECK(reset_file(environment->fault, environment->original,
        sizeof(environment->original), 0600));
    fault_context_init(&context, true);
    first = open_fault_storage(environment, MSCPD_STORAGE_READ_ONLY, &context);
    CHECK(first != NULL);
    CHECK(mscpd_storage_open(environment->writable, MSCPD_STORAGE_READ_ONLY,
        MSCPD_STORAGE_BLOCK_SIZE, &second).status == MSCPD_STORAGE_OK);
    if (first == NULL || second == NULL) {
        if (first != NULL) {
            CHECK(mscpd_storage_close(&first).status == MSCPD_STORAGE_OK);
        }
        if (second != NULL) {
            CHECK(mscpd_storage_close(&second).status == MSCPD_STORAGE_OK);
        }
        fault_context_destroy(&context);
        return;
    }
    CHECK(mscpd_storage_worker_start(first, 2U, &first_worker, &saved_error)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_worker_start(second, 2U, &second_worker, &saved_error)
        == MSCPD_STORAGE_WORKER_OK);
    if (first_worker == NULL || second_worker == NULL) {
        if (first_worker != NULL) {
            CHECK(mscpd_storage_worker_stop(first_worker, &saved_error)
                == MSCPD_STORAGE_WORKER_OK);
            CHECK(mscpd_storage_worker_destroy(&first_worker)
                == MSCPD_STORAGE_WORKER_OK);
        }
        if (second_worker != NULL) {
            CHECK(mscpd_storage_worker_stop(second_worker, &saved_error)
                == MSCPD_STORAGE_WORKER_OK);
            CHECK(mscpd_storage_worker_destroy(&second_worker)
                == MSCPD_STORAGE_WORKER_OK);
        }
        CHECK(mscpd_storage_close(&first).status == MSCPD_STORAGE_OK);
        CHECK(mscpd_storage_close(&second).status == MSCPD_STORAGE_OK);
        fault_context_destroy(&context);
        return;
    }
    memset(first_buffer, 0xa5, sizeof(first_buffer));
    memset(second_buffer, 0xa5, sizeof(second_buffer));
    memset(jobs, 0, sizeof(jobs));
    jobs[0].local_id = 31U;
    jobs[0].generation = generation(31U);
    jobs[0].storage = first;
    jobs[0].operation = MSCPD_STORAGE_JOB_READ;
    jobs[0].buffer = first_buffer;
    jobs[0].length = sizeof(first_buffer);
    jobs[1].local_id = 32U;
    jobs[1].generation = generation(32U);
    jobs[1].storage = second;
    jobs[1].operation = MSCPD_STORAGE_JOB_READ;
    jobs[1].buffer = second_buffer;
    jobs[1].length = sizeof(second_buffer);
    CHECK(mscpd_storage_worker_submit(first_worker, &jobs[0])
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(wait_for_blocked_read(&context));
    CHECK(mscpd_storage_worker_submit(first_worker, &jobs[1])
        == MSCPD_STORAGE_WORKER_INVALID);
    CHECK(mscpd_storage_worker_submit(second_worker, &jobs[1])
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(wait_for_completion(second_worker));
    CHECK(mscpd_storage_worker_take_completion(second_worker, &completion)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(completion.job.local_id == jobs[1].local_id
        && completion.job.storage == second
        && completion.result.status == MSCPD_STORAGE_OK);
    CHECK(memcmp(second_buffer, environment->original,
        sizeof(second_buffer)) == 0);
    blocked_descriptor.fd = mscpd_storage_worker_notification_fd(first_worker);
    blocked_descriptor.events = POLLIN;
    blocked_descriptor.revents = 0;
    CHECK(poll(&blocked_descriptor, 1U, 0) == 0);
    release_blocked_read(&context);
    CHECK(wait_for_completion(first_worker));
    CHECK(mscpd_storage_worker_take_completion(first_worker, &completion)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(completion.job.local_id == jobs[0].local_id
        && completion.job.storage == first
        && completion.result.status == MSCPD_STORAGE_OK);
    CHECK(memcmp(first_buffer, environment->original, sizeof(first_buffer)) == 0);
    CHECK(mscpd_storage_worker_stop(first_worker, &saved_error)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_worker_stop(second_worker, &saved_error)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(poll(&blocked_descriptor, 1U, 0) == 0);
    blocked_descriptor.fd = mscpd_storage_worker_notification_fd(second_worker);
    CHECK(poll(&blocked_descriptor, 1U, 0) == 0);
    CHECK(mscpd_storage_worker_destroy(&first_worker)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_worker_destroy(&second_worker)
        == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_close(&first).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_close(&second).status == MSCPD_STORAGE_OK);
    fault_context_destroy(&context);
}

int main(void)
{
    struct test_environment environment;
    uint8_t read_only_digest[TEST_DIGEST_SIZE] = {0U};

    if (!setup_environment(&environment)) {
        (void)fprintf(stderr, "Could not create an isolated temporary directory: %s\n", strerror(errno));
        cleanup_environment(&environment);
        return EXIT_FAILURE;
    }
    test_sha256();
    test_backend_contract(&environment);
    test_open_and_read_only(&environment, read_only_digest);
    test_permissions(&environment);
    test_writable_and_changed(&environment);
    test_fault_injection(&environment);
    test_sparse_boundary(&environment);
    test_worker_queue(&environment);
    test_worker_fifo(&environment);
    test_worker_shutdown(&environment);
    test_worker_backend_lanes(&environment);

    (void)printf("readonly_sha256=");
    print_digest(read_only_digest);
    (void)printf(
        " sparse_boundary=%" PRIu64 " endian=%s pointer=%zu off_t_bits=%zu checks=%u failures=%u skips=%u\n",
        UINT64_C(2147483648),
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        "big",
#else
        "little",
#endif
        sizeof(void *),
        sizeof(off_t) * 8U,
        checks,
        failures,
        skips
    );
    cleanup_environment(&environment);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
