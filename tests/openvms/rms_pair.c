/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 * Native OpenVMS RMS qualification client. Build once on each architecture.
 */
#include <descrip.h>
#include <lib$routines.h>
#include <rms.h>
#include <rmsdef.h>
#include <ssdef.h>
#include <starlet.h>
#include <syidef.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

#define TEST_KEY "DLMTEST1"
enum { KEY_SIZE = sizeof(TEST_KEY) - 1, RECORD_SIZE = KEY_SIZE + 1 };

struct indexed_file {
    struct FAB fab;
    struct NAM nam;
    struct RAB rab;
    struct XABKEY key;
    char expanded[NAM$C_MAXRSS], resultant[NAM$C_MAXRSS];
    char record[RECORD_SIZE];
    int open;
};

struct run {
    const char *path;
    char node[32], peer[32], file_id[64];
};

static int success(const char *operation, unsigned long status, unsigned long detail)
{
    if ((status & 1) != 0)
        return 1;
    fprintf(stderr, "%s failed: status=%08lX secondary=%08lX\n", operation, status, detail);
    return 0;
}

static int local_node(char node[32])
{
    int item = SYI$_NODENAME;
    unsigned short length = 0;
    struct dsc$descriptor_s name = {31, DSC$K_DTYPE_T, DSC$K_CLASS_S, 0};
    unsigned long status;
    name.dsc$a_pointer = node;
    status = lib$getsyi(&item, 0, &name, &length);
    if (!success("LIB$GETSYI", status, 0))
        return 0;
    while (length > 0 && length <= 31 && node[length - 1] == ' ')
        --length;
    if (length == 0 || length > 31) {
        fprintf(stderr, "Missing cluster node name\n");
        return 0;
    }
    node[length] = '\0';
    return 1;
}

static int same_file(struct run *run, const struct NAM *nam)
{
    char id[64];
    unsigned int i, length = (unsigned char)nam->nam$t_dvi[0];
    if (length == 0 || length >= sizeof(nam->nam$t_dvi)) {
        fprintf(stderr, "Missing RMS device identity\n");
        return 0;
    }
    for (i = 0; i < length; ++i)
        sprintf(id + 2 * i, "%02X", (unsigned int)(unsigned char)nam->nam$t_dvi[i + 1]);
    sprintf(id + 2 * length, "-%04X-%04X-%04X", (unsigned int)nam->nam$w_fid[0],
        (unsigned int)nam->nam$w_fid[1], (unsigned int)nam->nam$w_fid[2]);
    if (run->file_id[0] && strcmp(id, run->file_id) != 0) {
        fprintf(stderr, "File identity changed from %s to %s\n", run->file_id, id);
        return 0;
    }
    strcpy(run->file_id, id);
    return 1;
}

static int open_file(struct indexed_file *f, struct run *run, int create)
{
    unsigned long status;
    f->fab = cc$rms_fab;
    f->nam = cc$rms_nam;
    f->rab = cc$rms_rab;
    f->fab.fab$l_fna = (char *)run->path;
    f->fab.fab$b_fns = (unsigned char)strlen(run->path);
    f->fab.fab$l_nam = &f->nam;
    f->nam.nam$l_esa = f->expanded;
    f->nam.nam$b_ess = sizeof(f->expanded);
    f->nam.nam$l_rsa = f->resultant;
    f->nam.nam$b_rss = sizeof(f->resultant);
    if (create) {
        f->fab.fab$b_org = FAB$C_IDX;
        f->fab.fab$b_rfm = FAB$C_FIX;
        f->fab.fab$w_mrs = RECORD_SIZE;
        f->fab.fab$b_fac = FAB$M_PUT;
        f->key = cc$rms_xabkey;
        f->key.xab$b_dtp = XAB$C_STG;
        f->key.xab$b_siz0 = KEY_SIZE;
        f->fab.fab$l_xab = (void *)&f->key;
        status = sys$create(&f->fab);
    } else {
        f->fab.fab$b_fac = FAB$M_GET | FAB$M_UPD;
        f->fab.fab$b_shr = FAB$M_SHRGET | FAB$M_SHRUPD;
        status = sys$open(&f->fab);
    }
    if (!success(create ? "CREATE" : "OPEN", status, f->fab.fab$l_stv))
        return 0;
    f->open = 1;
    if (!same_file(run, &f->nam))
        return 0;
    f->rab.rab$l_fab = &f->fab;
    f->rab.rab$b_rac = RAB$C_KEY;
    f->rab.rab$l_kbf = TEST_KEY;
    f->rab.rab$b_ksz = KEY_SIZE;
    f->rab.rab$l_ubf = f->record;
    f->rab.rab$w_usz = RECORD_SIZE;
    f->rab.rab$l_rbf = f->record;
    status = sys$connect(&f->rab);
    return success("CONNECT", status, f->rab.rab$l_stv);
}

static int close_file(struct indexed_file *f)
{
    unsigned long status;
    if (!f->open)
        return 1;
    f->open = 0;
    status = sys$close(&f->fab);
    return success("CLOSE", status, f->fab.fab$l_stv);
}

static int check_value(struct indexed_file *f, char value)
{
    if (f->rab.rab$w_rsz != RECORD_SIZE || memcmp(f->record, TEST_KEY, KEY_SIZE) != 0
        || f->record[KEY_SIZE] != value) {
        fprintf(stderr, "GET returned the wrong record or value (expected %c)\n", value);
        return 0;
    }
    printf("GET key=%s value=%c\n", TEST_KEY, value);
    return 1;
}

static int read_value(struct indexed_file *f, char value)
{
    unsigned long status = sys$get(&f->rab);
    return success("GET", status, f->rab.rab$l_stv) && check_value(f, value);
}

static int write_value(struct indexed_file *f, char value)
{
    unsigned long status;
    memcpy(f->record, TEST_KEY, KEY_SIZE);
    f->record[KEY_SIZE] = value;
    f->rab.rab$w_rsz = RECORD_SIZE;
    status = value == '0' ? sys$put(&f->rab) : sys$update(&f->rab);
    if (!success(value == '0' ? "PUT" : "UPDATE", status, f->rab.rab$l_stv))
        return 0;
    printf("WROTE key=%s value=%c\n", TEST_KEY, value);
    return 1;
}

/* The control messages travel through the consoles or their pipes. Each one
 * identifies the sending node and the actual RMS device and file ID. */
static int announce(const struct run *run, const char *phase)
{
    if (printf("%s %s %s\n", phase, run->node, run->file_id) < 0 || fflush(stdout) == EOF) {
        perror("control output");
        return 0;
    }
    return 1;
}

static int receive_phase(struct run *run, const char *phase)
{
    char line[160], received[16], node[32], id[64], extra;
    fprintf(stderr, "Waiting up to 180 seconds for %s from the other node\n", phase);
    alarm(180);
    if (!fgets(line, sizeof(line), stdin)) {
        alarm(0);
        fprintf(stderr, "Control input ended before %s\n", phase);
        return 0;
    }
    alarm(0);
    if (!strchr(line, '\n') || sscanf(line, "%15s %31s %63s %c", received, node, id, &extra) != 3
        || strcmp(received, phase) != 0 || strcmp(node, run->node) == 0
        || (run->peer[0] && strcmp(node, run->peer) != 0)
        || strcmp(id, run->file_id) != 0) {
        fprintf(stderr, "Unexpected phase, node or device/file ID while waiting for %s\n", phase);
        return 0;
    }
    strcpy(run->peer, node);
    return 1;
}

static int holder(struct indexed_file *f, struct run *run, int wait_for_lock)
{
    return open_file(f, run, 1) && write_value(f, '0') && close_file(f)
        && open_file(f, run, 0) && read_value(f, '0') && announce(run, "HELD")
        && receive_phase(run, wait_for_lock ? "PENDING" : "LOCKED") && write_value(f, '1') && close_file(f)
        && announce(run, "RELEASED") && receive_phase(run, "UPDATED")
        && open_file(f, run, 0) && read_value(f, '2');
}

/* Use the same outstanding GET through completion. The holder may update
 * only after receiving PENDING, so a completed request cannot pass as a wait. */
static int wait_for_record(struct indexed_file *f, const struct run *run)
{
    unsigned long status, initial, completion;
    unsigned long saved_options = f->rab.rab$l_rop;
    int pending;

    f->rab.rab$l_rop |= RAB$M_WAT | RAB$M_TMO | RAB$M_ASY;
    f->rab.rab$b_tmo = 90;
    status = sys$get(&f->rab);
    initial = f->rab.rab$l_sts;
    printf("ASYNC GET returned=%08lX initial=%08lX\n", status, initial);
    if (status != RMS$_PENDING) {
        fprintf(stderr, "Expected RMS$_PENDING while holder owns the record\n");
        return 0;
    }
    pending = initial == 0 && announce(run, "PENDING");
    /* Drain the request even if the control channel failed. TMO bounds the
     * record-lock wait and the alarm bounds the overall service wait. */
    alarm(180);
    status = sys$wait(&f->rab);
    alarm(0);
    completion = f->rab.rab$l_sts;
    f->rab.rab$l_rop = saved_options;
    printf("WAIT returned=%08lX completion=%08lX\n", status, completion);
    return pending && success("WAIT", status, f->rab.rab$l_stv)
        && success("ASYNC GET", completion, f->rab.rab$l_stv)
        && check_value(f, '1');
}

static int contender(struct indexed_file *f, struct run *run, int wait_for_lock)
{
    unsigned long status;
    if (!open_file(f, run, 0) || !receive_phase(run, "HELD"))
        return 0;
    status = sys$get(&f->rab);
    if (status != RMS$_RLK) {
        fprintf(stderr, "Expected RMS$_RLK, got %08lX secondary=%08lX\n",
            status, (unsigned long)f->rab.rab$l_stv);
        return 0;
    }
    printf("GET key=%s RMS$_RLK=%08lX\n", TEST_KEY, status);
    if (wait_for_lock) {
        if (!wait_for_record(f, run) || !receive_phase(run, "RELEASED"))
            return 0;
    } else if (!announce(run, "LOCKED") || !receive_phase(run, "RELEASED")
        || !read_value(f, '1')) {
        return 0;
    }
    return write_value(f, '2') && close_file(f)
        && open_file(f, run, 0) && read_value(f, '2') && close_file(f)
        && announce(run, "UPDATED");
}

int main(int argc, char **argv)
{
    struct indexed_file file = {0};
    struct run run = {0};
    size_t length;
    int ok, wait_for_lock = argc == 4 && strcmp(argv[3], "wait") == 0;
    if ((argc != 3 && !wait_for_lock) || (strcmp(argv[1], "holder") && strcmp(argv[1], "contender"))) {
        fprintf(stderr, "Usage: rms_pair holder|contender device:[directory]fresh.idx;1 [wait]\n");
        return SS$_ABORT;
    }
    run.path = argv[2];
    length = strlen(run.path);
    if (length < 3 || length > NAM$C_MAXRSS || strcmp(run.path + length - 2, ";1")
        || strstr(run.path, "::") || strpbrk(run.path, "*%")) {
        fprintf(stderr, "Specify a local RMS filespec with an explicit ;1 version\n");
        return SS$_ABORT;
    }
    if (!local_node(run.node))
        return SS$_ABORT;
    ok = strcmp(argv[1], "holder") == 0 ? holder(&file, &run, wait_for_lock)
        : contender(&file, &run, wait_for_lock);
    if (!close_file(&file) || !ok || !announce(&run, "PASS"))
        return SS$_ABORT;
    return SS$_NORMAL;
}
