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

static int run(char *first, char *second)
{
    struct dsc$descriptor_s a = {0, DSC$K_DTYPE_T, DSC$K_CLASS_S, 0};
    struct dsc$descriptor_s b = a;
    struct lock_status held = {0}, other = {0};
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
    return normal("release first", sys$deq(held.id, 0, 0, 0));
}

int main(int argc, char **argv)
{
    int ok;
    if (argc != 3 || !strlen(argv[1]) || strlen(argv[1]) > 31
        || !strlen(argv[2]) || strlen(argv[2]) > 31 || !strcmp(argv[1], argv[2])) return SS$_ABORT;
    alarm(120);
    ok = run(argv[1], argv[2]);
    alarm(0);
    if (ok) puts("PASS cycle");
    return ok ? SS$_NORMAL : SS$_ABORT;
}
