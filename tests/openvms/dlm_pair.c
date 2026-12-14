/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 *
 * Direct named-lock interoperation test. Build with the default 32-bit
 * OpenVMS pointer ABI on both VAX and Alpha.
 */
#include <descrip.h>
#include <lckdef.h>
#include <lkidef.h>
#include <lib$routines.h>
#include <ssdef.h>
#include <syidef.h>
#include <starlet.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct lock_status {
    volatile unsigned short status;
    unsigned short reserved;
    unsigned int id;
    unsigned char value[16];
};

struct item {
    unsigned short length, code;
    void *address;
    unsigned int *returned;
};

static const unsigned char payload[16] = {
    0x00, 0x21, 0x43, 0x65, 0x87, 0xa9, 0xcb, 0xed,
    0xff, 0xde, 0xbc, 0x9a, 0x78, 0x56, 0x34, 0x12
};
static volatile sig_atomic_t blocked;

static void blocking_ast(void)
{
    blocked = 1;
}

static int success(const char *name, unsigned int status)
{
    if ((status & 1) != 0)
        return 1;
    fprintf(stderr, "%s status=%08X\n", name, status);
    return 0;
}

static int lock_info(unsigned int id, unsigned int *master, unsigned int *converting)
{
    unsigned short iosb[4] = {0};
    unsigned int ml = 0, cl = 0;
    struct item items[3] = {{4, LKI$_MSTCSID, master, &ml},
                            {4, LKI$_CVTCOUNT, converting, &cl}, {0}};
    unsigned int s = sys$getlkiw(0, &id, items, iosb, 0, 0, 0);
    if (ml != 4 || cl != 4 || *master == 0)
        fprintf(stderr, "GETLKI lengths=%u/%u master=%08X conversions=%u\n",
            (unsigned int)ml, (unsigned int)cl, *master, *converting);
    return success("GETLKIW", s) && success("GETLKI completion", iosb[0])
        && ml == 4 && cl == 4 && *master != 0;
}

static int holder(struct dsc$descriptor_s *name, int rundown, unsigned int expected_master)
{
    struct lock_status lock = {0};
    char input[80], expected[80];
    unsigned int master = 0, converting = 0, s;
    s = sys$enqw(0, LCK$K_EXMODE, &lock, LCK$M_SYSTEM, name,
                 0, 0, 0, blocking_ast, 0, 0);
    if (!success("ENQW EX", s) || !success("EX completion", lock.status)
        || !lock_info(lock.id, &master, &converting))
        return 0;
    if (expected_master && master != expected_master) {
        fprintf(stderr, "Wrong holder master=%08X expected=%08X\n", master, expected_master);
        return 0;
    }
    if (rundown) {
        memcpy(lock.value, payload, sizeof(payload));
        s = sys$enqw(0, LCK$K_EXMODE, &lock, LCK$M_CONVERT | LCK$M_VALBLK,
                     0, 0, 0, 0, blocking_ast, 0, 0);
        if (!success("publish initial value", s) || lock.status != SS$_NORMAL)
            return 0;
    }
    printf("HELD %s master=%08X\n", name->dsc$a_pointer, master);
    fflush(stdout);
    sprintf(expected, "QUEUED %s\n", name->dsc$a_pointer);
    if (!fgets(input, sizeof(input), stdin) || strcmp(input, expected) != 0) {
        fprintf(stderr, "Missing contender acknowledgement\n");
        return 0;
    }
    /* Remote ENQ can return before the master has received the request. */
    do {
        if (!lock_info(lock.id, &master, &converting))
            return 0;
        if (!blocked || converting == 0)
            sleep(1);
    } while (!blocked || converting == 0);
    printf("BLOCKING_AST conversions=%u master=%08X\n", converting, master);
    if (rundown) {
        puts("EXIT_WITH_EX");
        return 1;
    }
    if (expected_master) {
        unsigned int original = lock.id;
        memcpy(lock.value, payload, sizeof(payload));
        s = sys$enqw(0, LCK$K_NLMODE, &lock, LCK$M_CONVERT | LCK$M_VALBLK,
                     0, 0, 0, 0, 0, 0, 0);
        if (!success("downgrade EX to NL", s) || lock.status != SS$_NORMAL || lock.id != original)
            return 0;
        printf("DOWNGRADED EX->NL master=%08X lock=%08X\n", master, original);
        return success("DEQ NL", sys$deq(lock.id, 0, 0, 0));
    }
    return success("DEQ EX with value", sys$deq(lock.id, (void *)payload, 0, 0));
}

static int contender(struct dsc$descriptor_s *name, int rundown, unsigned int expected_master, int witness)
{
    struct lock_status lock = {0};
    unsigned int master = 0, converting = 0, ef = 0, s;
    if (!success("LIB$GET_EF", lib$get_ef(&ef)))
        return 0;
    s = sys$enqw(ef, LCK$K_NLMODE, &lock, LCK$M_SYSTEM, name, 0, 0, 0, 0, 0, 0);
    if (!success("ENQW NL", s) || !success("NL completion", lock.status))
        return 0;
    if (expected_master) {
        char line[24];
        if (!lock_info(lock.id, &master, &converting) || master != expected_master) {
            fprintf(stderr, "Unexpected NL master=%08X expected=%08X\n", master, expected_master);
            return 0;
        }
        printf("NL %s master=%08X\n", name->dsc$a_pointer, master);
        fflush(stdout);
        if (witness) {
            if (!fgets(line, sizeof(line), stdin) || strcmp(line, "RELEASE\n") != 0)
                return 0;
            return success("release witness NL", sys$deq(lock.id, 0, 0, 0))
                && success("LIB$FREE_EF", lib$free_ef(&ef));
        }
    }
    lock.status = 0;
    s = sys$enqw(ef, LCK$K_EXMODE, &lock, LCK$M_CONVERT | LCK$M_NOQUEUE,
                 0, 0, 0, 0, 0, 0, 0);
    printf("NOQUEUE return=%08X completion=%04X\n", s, (unsigned int)lock.status);
    if (s != SS$_NOTQUEUED && (!(s & 1) || lock.status != SS$_NOTQUEUED)) {
        fprintf(stderr, "Expected SS$_NOTQUEUED\n");
        return 0;
    }
    lock.status = 0;
    s = sys$enq(ef, LCK$K_EXMODE, &lock, LCK$M_CONVERT | LCK$M_VALBLK,
                0, 0, 0, 0, 0, 0, 0);
    if (!success("ENQ conversion", s) || lock.status != 0) {
        fprintf(stderr, "Conversion did not remain pending\n");
        return 0;
    }
    printf("QUEUED %s\n", name->dsc$a_pointer);
    fflush(stdout);
    if (!success("WAITFR", sys$waitfr(ef)) || !lock_info(lock.id, &master, &converting))
        return 0;
    if (rundown) {
        if (lock.status != SS$_VALNOTVALID) {
            fprintf(stderr, "Expected SS$_VALNOTVALID, got %04X\n", (unsigned int)lock.status);
            return 0;
        }
        printf("GRANTED EX master=%08X SS$_VALNOTVALID=%04X\n", master, (unsigned int)lock.status);
        /* Publish a replacement on a down-conversion, then read it back. */
        memcpy(lock.value, payload, sizeof(payload));
        s = sys$enqw(ef, LCK$K_NLMODE, &lock, LCK$M_CONVERT | LCK$M_VALBLK,
                     0, 0, 0, 0, 0, 0, 0);
        if (!success("replace value", s) || lock.status != SS$_NORMAL)
            return 0;
        memset(lock.value, 0, sizeof(lock.value));
        s = sys$enqw(ef, LCK$K_EXMODE, &lock, LCK$M_CONVERT | LCK$M_VALBLK,
                     0, 0, 0, 0, 0, 0, 0);
        if (!success("read replacement", s) || lock.status != SS$_NORMAL)
            return 0;
    }
    if ((expected_master && master != expected_master) || lock.status != SS$_NORMAL
        || memcmp(lock.value, payload, sizeof(payload)) != 0) {
        fprintf(stderr, "Conversion completion=%04X or value block mismatch\n", (unsigned int)lock.status);
        return 0;
    }
    printf("%s EX master=%08X value_bytes=%u\n", rundown ? "VALID" : "GRANTED", master, (unsigned int)sizeof(payload));
    return success("DEQ EX", sys$deq(lock.id, 0, 0, 0))
        && success("LIB$FREE_EF", lib$free_ef(&ef));
}

/* The surviving process keeps its original PR lock until after its master has left. */
static int departure_phase(const char *wanted)
{
    char line[32];
    if (fgets(line, sizeof(line), stdin) == NULL || strcmp(line, wanted) != 0) {
        fprintf(stderr, "Missing departure phase %s", wanted);
        return 0;
    }
    return 1;
}

static int master_departure(struct dsc$descriptor_s *name, int seed)
{
    struct lock_status lock = {0};
    unsigned int master = 0, before = 0, converting = 0, s, local = 0;
    unsigned int item = SYI$_NODE_CSID;
    if (!success("get local CSID", lib$getsyi(&item, &local)) || local == 0)
        return 0;
    s = sys$enqw(0, seed ? LCK$K_EXMODE : LCK$K_PRMODE, &lock,
                 seed ? LCK$M_SYSTEM : (LCK$M_SYSTEM | LCK$M_VALBLK),
                 name, 0, 0, 0, 0, 0, 0);
    if (!success("acquire departure lock", s) || lock.status != SS$_NORMAL ||
        !lock_info(lock.id, &master, &converting))
        return 0;
    if (seed) {
        if (master != local) {
            fprintf(stderr, "Use a fresh resource mastered by this node\n");
            return 0;
        }
        memcpy(lock.value, payload, sizeof(payload));
        s = sys$enqw(0, LCK$K_PRMODE, &lock, LCK$M_CONVERT | LCK$M_VALBLK,
                     0, 0, 0, 0, 0, 0, 0);
        if (!success("publish departure value", s) || lock.status != SS$_NORMAL)
            return 0;
        printf("SEEDED %s master=%08X\n", name->dsc$a_pointer, master);
        fflush(stdout);
        if (!departure_phase("RELEASE\n"))
            return 0;
    } else {
        unsigned int original_lock = lock.id;
        if (master == local || memcmp(lock.value, payload, sizeof(payload)) != 0) {
            fprintf(stderr, "Expected a remote master and the published value\n");
            return 0;
        }
        printf("RETAINED %s local=%08X master=%08X lock=%08X\n",
               name->dsc$a_pointer, local, master, lock.id);
        fflush(stdout);
        if (!departure_phase("BEFORE\n") || !lock_info(lock.id, &before, &converting)
            || before != master)
            return 0;
        printf("BEFORE master=%08X lock=%08X\n", before, lock.id);
        fflush(stdout);
        if (!departure_phase("AFTER\n") || !lock_info(lock.id, &master, &converting)
            || master != local || master == before)
            return 0;
        memset(lock.value, 0, sizeof(lock.value));
        s = sys$enqw(0, LCK$K_EXMODE, &lock, LCK$M_CONVERT | LCK$M_VALBLK,
                     0, 0, 0, 0, 0, 0, 0);
        if (!success("upgrade retained lock", s) || lock.status != SS$_NORMAL ||
            lock.id != original_lock || memcmp(lock.value, payload, sizeof(payload)) != 0) {
            fprintf(stderr, "Retained EX completion=%04X or value/ID mismatch\n", (unsigned int)lock.status);
            return 0;
        }
        printf("REMASTERED local=%08X master=%08X lock=%08X value_bytes=%u\n",
               local, master, lock.id, (unsigned int)sizeof(payload));
    }
    return success("release departure lock", sys$deq(lock.id, 0, 0, 0));
}

static int cancel_requests(struct dsc$descriptor_s *name, unsigned int expected)
{
    struct lock_status retained = {0}, fresh = {0};
    unsigned int ef = 0, master = 0, converting = 0, original, s;
    if (!success("allocate cancellation event flag", lib$get_ef(&ef)))
        return 0;
    s = sys$enqw(ef, LCK$K_NLMODE, &retained, LCK$M_SYSTEM, name, 0, 0, 0, 0, 0, 0);
    if (!success("acquire NL", s) || retained.status != SS$_NORMAL
        || !lock_info(retained.id, &master, &converting) || master != expected)
        return 0;
    original = retained.id;
    retained.status = 0;
    s = sys$enq(ef, LCK$K_EXMODE, &retained, LCK$M_CONVERT, 0, 0, 0, 0, 0, 0, 0);
    if (!success("queue conversion", s) || retained.status)
        return 0;
    puts("PENDING CONVERSION"); fflush(stdout);
    if (!departure_phase("CANCEL\n") || !success("cancel conversion", sys$deq(original, 0, 0, LCK$M_CANCEL))
        || !success("wait for canceled conversion", sys$waitfr(ef)) || retained.status != SS$_CANCEL
        || retained.id != original || !lock_info(original, &master, &converting) || master != expected || converting)
        return 0;
    printf("CANCELED CONVERSION status=%04X retained=%08X master=%08X\n", retained.status, original, master);
    s = sys$enq(ef, LCK$K_EXMODE, &fresh, LCK$M_SYSTEM, name, 0, 0, 0, 0, 0, 0);
    if (!success("queue fresh EX", s) || fresh.status)
        return 0;
    puts("PENDING NEW"); fflush(stdout);
    if (!departure_phase("CANCEL\n") || !success("cancel initial request", sys$deq(fresh.id, 0, 0, LCK$M_CANCEL))
        || !success("wait for withdrawn request", sys$waitfr(ef)))
        return 0;
    printf("WITHDRAWN NEW completion=%04X\n", fresh.status);
    /* An initial request is dequeued outright. Canceling a conversion retains its lock. */
    if (fresh.status != SS$_ABORT)
        return 0;
    s = sys$deq(fresh.id, 0, 0, 0);
    if (s != SS$_IVLOCKID) {
        fprintf(stderr, "Released canceled ID returned %08X\n", s);
        return 0;
    }
    printf("CANCELED NEW status=%04X invalid_id=%08X\n", fresh.status, s);
    puts("RETRY CONVERSION"); fflush(stdout);
    s = sys$enqw(ef, LCK$K_EXMODE, &retained, LCK$M_CONVERT | LCK$M_VALBLK, 0, 0, 0, 0, 0, 0, 0);
    if (!success("retry EX", s) || retained.status != SS$_NORMAL || retained.id != original
        || memcmp(retained.value, payload, sizeof(payload)) || !lock_info(original, &master, &converting)
        || master != expected)
        return 0;
    printf("RETRIED EX lock=%08X master=%08X value_bytes=16\n", original, master);
    return success("release retried EX", sys$deq(original, 0, 0, 0)) && success("free event flag", lib$free_ef(&ef));
}

int main(int argc, char **argv)
{
    struct dsc$descriptor_s resource = {0, DSC$K_DTYPE_T, DSC$K_CLASS_S, 0};
    int ok, rundown = argc == 4 && strcmp(argv[3], "rundown") == 0;
    int departure = argc == 4 && strcmp(argv[3], "departure") == 0;
    int witness = argc == 4 && strcmp(argv[1], "witness") == 0;
    int downgrade = argc == 4 && strcmp(argv[1], "downgrade") == 0;
    int cancel = argc == 4 && strcmp(argv[1], "cancel") == 0;
    int mixed = argc == 4 && (cancel || downgrade || witness || strcmp(argv[1], "waiter") == 0);
    unsigned int expected = 0;
    if (mixed) {
        char *end = 0;
        expected = (unsigned int)strtoul(argv[3], &end, 16);
        if (strlen(argv[3]) != 8 || *end || !expected)
            return SS$_ABORT;
    }
    if ((!mixed && ((argc != 3 && !rundown && !departure)
           || (strcmp(argv[1], "holder") && strcmp(argv[1], "contender"))))
        || !argv[2][0] || strlen(argv[2]) > 31) {
        fprintf(stderr, "Usage: DLM_PAIR holder|contender name [rundown|departure]\n");
        fprintf(stderr, "       DLM_PAIR witness|waiter|downgrade|cancel name master-csid-in-hex\n");
        return SS$_ABORT;
    }
    if (offsetof(struct lock_status, value) != 8 || sizeof(struct item) != 12) {
        fprintf(stderr, "Wrong lock or item-list layout\n");
        return SS$_ABORT;
    }
    resource.dsc$a_pointer = argv[2];
    resource.dsc$w_length = (unsigned short)strlen(argv[2]);
    /* A failed test exits the image, which runs down its process-owned locks. */
    alarm(departure ? 900 : 120);
    if (cancel)
        ok = cancel_requests(&resource, expected);
    else if (departure)
        ok = master_departure(&resource, strcmp(argv[1], "holder") == 0);
    else
        ok = (downgrade || strcmp(argv[1], "holder") == 0) ? holder(&resource, rundown, expected) : contender(&resource, rundown, expected, witness);
    alarm(0);
    if (!ok)
        return SS$_ABORT;
    printf("PASS %s %s\n", argv[1], argv[2]);
    return SS$_NORMAL;
}
