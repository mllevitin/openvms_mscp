/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 *
 * Run the holder and waiter on separate OpenVMS members. Both start with
 * independent parent lock IDs for the same resource hierarchy.
 */
#include <descrip.h>
#include <lckdef.h>
#include <lib$routines.h>
#include <lkidef.h>
#include <ssdef.h>
#include <starlet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct lksb {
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
static const unsigned char value[16] = {0x78,0x08,0x34,0,5,7,12,9,0xad,0x6b,0xdd,0x22,0x3e,0x90,0,0xff};
static int ok(const char *action, unsigned int s)
{
    if (s & 1) return 1;
    fprintf(stderr, "%s status=%08X\n", action, s);
    return 0;
}

static int lock_named(struct lksb *ls, unsigned int parent, struct dsc$descriptor_s *name, unsigned int mode)
{
    unsigned int s = sys$enqw(0, mode, ls, parent ? 0 : LCK$M_SYSTEM, name, parent, 0, 0, 0, 0, 0);
    return ok("ENQW", s) && ok("ENQW completion", ls->status);
}

static int info(unsigned int id, unsigned int expected, unsigned int children)
{
    unsigned int master = 0, refs = 0, ml = 0, rl = 0;
    unsigned short iosb[4] = {0};
    struct item items[3] = {{4, LKI$_MSTCSID, &master, &ml}, {4, LKI$_LCKREFCNT, &refs, &rl}, {0}};
    unsigned int s = sys$getlkiw(0, &id, items, iosb, 0, 0, 0);
    if (!ok("GETLKI", s) || !ok("GETLKI completion", iosb[0]) || ml != 4 || rl != 4
        || master != expected || refs != children) {
        fprintf(stderr, "GETLKI lock=%08X master=%08X children=%u expected=%08X/%u\n", id, master, refs, expected, children);
        return 0;
    }
    return 1;
}
static int run(int holder, char *root_name, unsigned int master)
{
    struct dsc$descriptor_s root = {0, DSC$K_DTYPE_T, DSC$K_CLASS_S, 0};
    static char binary_name[3] = {'X', 0, (char)0xff};
    struct dsc$descriptor_s leaf = {3, DSC$K_DTYPE_T, DSC$K_CLASS_S, binary_name};
    $DESCRIPTOR(left_name, "LEFT"); $DESCRIPTOR(right_name, "RIGHT");
    struct lksb root_lock = {0}, left = {0}, right = {0}, left_leaf = {0}, right_leaf = {0}, rejected = {0};
    unsigned int ef = 0, s;
    char line[32];
    root.dsc$a_pointer = root_name;
    root.dsc$w_length = (unsigned short)strlen(root_name);
    if (!lock_named(&root_lock, 0, &root, LCK$K_NLMODE)
        || !lock_named(&left, root_lock.id, &left_name, LCK$K_NLMODE)
        || !lock_named(&right, root_lock.id, &right_name, LCK$K_NLMODE)
        || !info(root_lock.id, master, 2)) return 0;
    if (holder) {
        if (!lock_named(&left_leaf, left.id, &leaf, LCK$K_EXMODE)
            || !info(left_leaf.id, master, 0) || !info(left.id, master, 1)) return 0;
        printf("HELD LEFT master=%08X lock=%08X\n", master, left_leaf.id); fflush(stdout);
        if (!fgets(line,sizeof(line),stdin) || strcmp(line,"RELEASE\n") != 0
            || !ok("publish LEFT",sys$deq(left_leaf.id, (void *)value, 0, 0))) return 0;
    } else {
        if (!lock_named(&right_leaf, right.id, &leaf, LCK$K_EXMODE) || !info(right_leaf.id, master, 0)
            || !info(right.id, master, 1)) return 0;
        s = sys$deq(right.id, 0, 0, 0);
        if (s != SS$_SUBLOCKS) { fprintf(stderr,"parent DEQ=%08X\n",s); return 0; }
        s = sys$enqw(0, LCK$K_EXMODE, &rejected, LCK$M_NOQUEUE, &leaf, left.id, 0, 0, 0, 0, 0);
        if (s != SS$_NOTQUEUED && (!(s & 1) || rejected.status != SS$_NOTQUEUED)) return 0;
        if (!ok("allocate EF",lib$get_ef(&ef))) return 0;
        s = sys$enq(ef, LCK$K_EXMODE, &left_leaf, LCK$M_VALBLK, &leaf, left.id, 0, 0, 0, 0, 0);
        if (!ok("queue LEFT",s) || left_leaf.status) return 0;
        printf("QUEUED LEFT; HELD RIGHT master=%08X lock=%08X\n",master,right_leaf.id); fflush(stdout);
        if (!ok("wait for LEFT",sys$waitfr(ef)) || left_leaf.status != SS$_NORMAL
            || memcmp(left_leaf.value,value,sizeof(value)) || !info(left_leaf.id,master,0)
            || !ok("release LEFT",sys$deq(left_leaf.id,0,0,0)) || !ok("release RIGHT",sys$deq(right_leaf.id,0,0,0))
            || !ok("free EF",lib$free_ef(&ef))) return 0;
        printf("GRANTED LEFT master=%08X value_bytes=16\n",master);
    }
    return info(left.id,master,0) && info(right.id,master,0)
        && ok("release LEFT parent",sys$deq(left.id,0,0,0)) && ok("release RIGHT parent",sys$deq(right.id,0,0,0))
        && info(root_lock.id,master,0) && ok("release root",sys$deq(root_lock.id,0,0,0));
}
int main(int argc, char **argv)
{
    char *end;
    unsigned int master;
    if (argc != 4 || (strcmp(argv[1],"holder") && strcmp(argv[1],"waiter"))
        || !argv[2][0] || strlen(argv[2]) > 31 || strlen(argv[3]) != 8) return SS$_ABORT;
    master = (unsigned int)strtoul(argv[3],&end,16);
    if (!master || *end) return SS$_ABORT;
    alarm(120);
    if (!run(!strcmp(argv[1],"holder"),argv[2],master)) return SS$_ABORT;
    printf("PASS %s %s\n",argv[1],argv[2]);
    return SS$_NORMAL;
}
