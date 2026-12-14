/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* The clock is injected; this tests policy, not a live drain. */
#include "mscpd/daemon/shutdown.h"

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned int checks;
static unsigned int failures;
#define CHECK(expr) do { ++checks; if (!(expr)) { ++failures; } } while (0)

static int before_restart;

static bool restart_test(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return false;
    }
    if (pid == 0) {
        int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            perror("opening test descriptor");
            _exit(1);
        }
        char descriptor[32], original_pid[32];
        (void)snprintf(descriptor, sizeof(descriptor), "%d", fd);
        (void)snprintf(original_pid, sizeof(original_pid), "%ld", (long)getpid());
        /* A caller-supplied argv[0] must not select the executable. */
        char *args[] = {"unused-name", "after-restart", descriptor, original_pid, NULL};
        before_restart = 1;
        (void)mscpd_restart_process(args);
        perror("replacing test process image");
        _exit(1);
    }
    int status;
    pid_t waited;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "after-restart") == 0) {
        return !before_restart && getpid() == (pid_t)strtol(argv[3], NULL, 10)
            && fcntl(atoi(argv[2]), F_GETFD) < 0 && errno == EBADF ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    CHECK(restart_test());
    struct mscpd_shutdown state = {0};
    CHECK(mscpd_shutdown_step(NULL, true, 0U, true) == MSCPD_SHUTDOWN_INVALID);
    CHECK(mscpd_shutdown_step(&state, false, 100U, false) == MSCPD_SHUTDOWN_RUN);
    CHECK(mscpd_shutdown_step(&state, false, 101U, true) == MSCPD_SHUTDOWN_RUN);
    CHECK(mscpd_shutdown_step(&state, true, 102U, true) == MSCPD_SHUTDOWN_DRAIN);
    CHECK(state.requested && state.started_ms == 102U);
    CHECK(mscpd_shutdown_step(&state, false, 103U, true) == MSCPD_SHUTDOWN_DRAIN);
    CHECK(mscpd_shutdown_step(&state, true, 5101U, true) == MSCPD_SHUTDOWN_DRAIN);
    CHECK(state.started_ms == 102U); /* A repeated signal does not extend it. */
    CHECK(mscpd_shutdown_step(&state, true, 5102U, true) == MSCPD_SHUTDOWN_TIMEOUT);
    CHECK(mscpd_shutdown_step(&state, true, 5102U, false) == MSCPD_SHUTDOWN_DONE);
    CHECK(mscpd_shutdown_step(&state, true, 101U, false) == MSCPD_SHUTDOWN_INVALID);
    state = (struct mscpd_shutdown){0};
    CHECK(mscpd_shutdown_step(&state, true, UINT64_MAX - 1U, true)
        == MSCPD_SHUTDOWN_DRAIN);
    CHECK(mscpd_shutdown_step(&state, true, UINT64_MAX, true) == MSCPD_SHUTDOWN_DRAIN);
    CHECK(mscpd_shutdown_step(&state, true, UINT64_MAX, false) == MSCPD_SHUTDOWN_DONE);
    state = (struct mscpd_shutdown){0};
    CHECK(mscpd_shutdown_step(&state, true, 0U, false) == MSCPD_SHUTDOWN_DONE);
    (void)printf("shutdown policy checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
