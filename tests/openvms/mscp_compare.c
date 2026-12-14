/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* Run on an idle, foreign-mounted MSCP scratch disk. No disk writes. */
#include <descrip.h>
#include <iodef.h>
#include <ssdef.h>
#include <starlet.h>
#include <stdio.h>
#include <string.h>

enum { TEST_LBN = 64, TEST_LENGTH = 1024, DIFFERENCE = 777 };

static int check(unsigned short channel, const char *label, unsigned int function,
    unsigned char *data, unsigned short expected, unsigned short count)
{
    unsigned short iosb[4] = {0};
    unsigned int status = sys$qiow(0, channel, function, iosb, 0, 0,
        data, TEST_LENGTH, TEST_LBN, 0, 0, 0);

    printf("%s sys=%X io=%X bytes=%u\n", label, status,
        (unsigned int)iosb[0], (unsigned int)iosb[1]);
    return (status & 1U) && iosb[0] == expected && iosb[1] == count;
}

int main(int argc, char **argv)
{
    $DESCRIPTOR(device, "");
    unsigned char data[TEST_LENGTH];
    unsigned short channel;
    unsigned int status;
    int passed;

    if (argc != 2 || strlen(argv[1]) > 255U) {
        fprintf(stderr, "Usage: MSCP_COMPARE device\n");
        return SS$_ABORT;
    }
    device.dsc$a_pointer = argv[1];
    device.dsc$w_length = (unsigned short)strlen(argv[1]);
    status = sys$assign(&device, &channel, 0, 0);
    if (!(status & 1U)) {
        return status;
    }
    passed = check(channel, "READ", IO$_READLBLK | IO$M_INHRETRY,
        data, SS$_NORMAL, TEST_LENGTH);
    if (passed) {
        passed = check(channel, "MATCH", IO$_WRITECHECK,
            data, SS$_NORMAL, TEST_LENGTH);
        data[DIFFERENCE] ^= 1U;
        passed &= check(channel, "DIFF", IO$_WRITECHECK | IO$M_INHRETRY,
            data, SS$_DATACHECK, DIFFERENCE);
        data[DIFFERENCE] ^= 1U;
        passed &= check(channel, "MATCH2", IO$_WRITECHECK,
            data, SS$_NORMAL, TEST_LENGTH);
    }
    status = sys$dassgn(channel);
    if (!(status & 1U)) {
        return status;
    }
    printf("RESULT=%d\n", passed);
    return passed ? SS$_NORMAL : SS$_ABORT;
}
