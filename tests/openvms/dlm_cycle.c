/* SPDX-License-Identifier: Apache-2.0
 * Created by Codex & mlevitin.
 */
#include <descrip.h>
#include <lckdef.h>
#include <lkidef.h>
#include <ssdef.h>
#include <starlet.h>

#include <stdio.h>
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

static int normal(const char *where, unsigned int status)
{
    if (status & 1) return 1;
    fprintf(stderr, "%s status=%08X\n", where, status);
    return 0;
}

static int run(char *first, char *second, int hold_witness)
{
    struct dsc$descriptor_s a = {0, DSC$K_DTYPE_T, DSC$K_CLASS_S, 0};
    struct dsc$descriptor_s b = a;
    struct lock_status held = {0}, other = {0}, witness = {0};
    unsigned int master = 0, len = 0, st, grant;
    struct item items[] = {{4, LKI$_MSTCSID, &master, &len}, {0}};
    unsigned short iosb[4] = {0};
    char line[16];
    a.dsc$a_pointer = first;
    b.dsc$a_pointer = second;
    a.dsc$w_length = (unsigned short)strlen(first);
    b.dsc$w_length = (unsigned short)strlen(second);
    st = sys$enqw(0, LCK$K_EXMODE, &held, LCK$M_SYSTEM, &a, 0, 0, 0, 0, 0, 0);
    if (!normal("initial ENQW", st) || held.status != SS$_NORMAL) return 0;
    st = sys$getlkiw(0, &held.id, items, iosb, 0, 0, 0);
    if (!normal("GETLKIW", st) || !normal("GETLKIW IOSB", iosb[0]) || len != 4) return 0;
    if (hold_witness) {
        st = sys$enqw(0, LCK$K_NLMODE, &witness, LCK$M_SYSTEM, &b, 0, 0, 0, 0, 0, 0);
        if (!normal("witness ENQW", st) || witness.status != SS$_NORMAL) return 0;
    }
    printf("HELD %s lkid=%08X master=%08X\n", first, held.id, master);
    fflush(stdout);
    if (!fgets(line, sizeof(line), stdin) || strcmp(line, "ARM\n")) return 0;
    printf("REQUEST %s\n", second);
    fflush(stdout);
    st = sys$enqw(0, LCK$K_EXMODE, &other, LCK$M_SYSTEM, &b, 0, 0, 0, 0, 0, 0);
    if (!normal("second ENQW", st)) return 0;
    grant = other.status;
    if (grant != SS$_NORMAL && grant != SS$_DEADLOCK) {
        fprintf(stderr, "unexpected completion=%04X\n", grant);
        return 0;
    }
    printf("RESULT %s status=%04X\n", grant == SS$_DEADLOCK ? "VICTIM" : "GRANTED", grant);
    if (grant == SS$_NORMAL && !normal("release second", sys$deq(other.id, 0, 0, 0))) return 0;
    if (!normal("release first", sys$deq(held.id, 0, 0, 0))) return 0;
    return !hold_witness || normal("release witness", sys$deq(witness.id, 0, 0, 0));
}

/* Both processes initially hold PR on one root. The losing conversion must
 * retain the old mode and LKID before it releases the lock for the winner. */
static int convert_cycle(char *name)
{
    struct dsc$descriptor_s resource = {0, DSC$K_DTYPE_T, DSC$K_CLASS_S, 0};
    struct lock_status lock = {0};
    unsigned int id, master = 0, mlen = 0, slen = 0, st, result;
    struct { unsigned char requested, granted, queue; } state = {0};
    unsigned int conversions = 0, clen = 0;
    struct item items[] = {{4, LKI$_MSTCSID, &master, &mlen},
                           {4, LKI$_CVTCOUNT, &conversions, &clen},
                           {3, LKI$_STATE, &state, &slen}, {0}};
    unsigned short iosb[4] = {0};
    char line[16];
    resource.dsc$a_pointer = name;
    resource.dsc$w_length = (unsigned short)strlen(name);
    st = sys$enqw(0, LCK$K_PRMODE, &lock, LCK$M_SYSTEM, &resource, 0, 0, 0, 0, 0, 0);
    if (!normal("initial PR", st) || lock.status != SS$_NORMAL) return 0;
    id = lock.id;
    st = sys$getlkiw(0, &id, items, iosb, 0, 0, 0);
    if (!normal("initial GETLKIW", st) || !normal("initial IOSB", iosb[0]) || mlen != 4
        || slen != 3 || state.granted != LCK$K_PRMODE) return 0;
    printf("HELD %s lkid=%08X master=%08X\n", name, id, master);
    fflush(stdout);
    while (fgets(line, sizeof(line), stdin)) {
        if (!strcmp(line, "ARM\n")) break;
        if (!strcmp(line, "RELEASE\n")) return normal("release PR", sys$deq(id, 0, 0, 0));
        if (strcmp(line, "CHECK\n")) return 0;
        st = sys$getlkiw(0, &id, items, iosb, 0, 0, 0);
        if (!normal("GETLKIW check", st) || !normal("check IOSB", iosb[0]) || lock.id != id
            || mlen != 4 || slen != 3 || clen != 4 || state.granted != LCK$K_PRMODE) return 0;
        printf("CHECK lkid=%08X master=%08X converting=%u mode=PR\n", id, master, conversions);
        fflush(stdout);
    }
    if (feof(stdin) || ferror(stdin)) return 0;
    printf("REQUEST %s\n", name);
    fflush(stdout);
    st = sys$enqw(0, LCK$K_EXMODE, &lock, LCK$M_CONVERT, 0, 0, 0, 0, 0, 0, 0);
    if (!normal("convert EX", st) || lock.id != id) return 0;
    result = lock.status;
    if (result != SS$_DEADLOCK && result != SS$_NORMAL) return 0;
    st = sys$getlkiw(0, &id, items, iosb, 0, 0, 0);
    if (!normal("final GETLKIW", st) || !normal("final IOSB", iosb[0]) || slen != 3
        || state.granted != (result == SS$_DEADLOCK ? LCK$K_PRMODE : LCK$K_EXMODE)) return 0;
    printf("RESULT %s status=%04X lkid=%08X mode=%s\n", result == SS$_DEADLOCK ? "VICTIM" : "GRANTED",
        result, id, state.granted == LCK$K_PRMODE ? "PR" : "EX");
    return normal("release converted lock", sys$deq(id, 0, 0, 0));
}

int main(int argc, char **argv)
{
    int ok;
    if (argc != 3 && argc != 4) return SS$_ABORT;
    if (!strlen(argv[1]) || strlen(argv[1]) > 31 || !strlen(argv[2]) || strlen(argv[2]) > 31)
        return SS$_ABORT;
    if (argc == 4 && strcmp(argv[3], "witness")) return SS$_ABORT;
    alarm(120);
    if (argc == 3 && !strcmp(argv[1], "--convert")) ok = convert_cycle(argv[2]);
    else if (!strcmp(argv[1], argv[2])) ok = 0;
    else ok = run(argv[1], argv[2], argc == 4);
    alarm(0);
    if (ok) puts("PASS cycle");
    return ok ? SS$_NORMAL : SS$_ABORT;
}
