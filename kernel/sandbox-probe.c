#define _GNU_SOURCE
#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static pthread_barrier_t gate;

static int filter_works(void)
{
    if (prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L) != 1 ||
        prctl(PR_GET_SECCOMP, 0L, 0L, 0L, 0L) != SECCOMP_MODE_FILTER ||
        syscall(SYS_getpid) <= 0)
        return 0;
    errno = 0;
    return syscall(SYS_getppid) == -1 && errno == EACCES;
}

static void *check_worker(void *result)
{
    pthread_barrier_wait(&gate);
    *(int *)result = filter_works();
    return NULL;
}

static int check_filter(void)
{
    struct sock_filter instructions[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_ARM, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getppid, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog program = {
        .len = sizeof instructions / sizeof instructions[0],
        .filter = instructions,
    };
    pthread_t worker;
    int worker_result = 0;
    if (pthread_barrier_init(&gate, NULL, 2) ||
        pthread_create(&worker, NULL, check_worker, &worker_result)) {
        fputs("Could not start the filter test thread\n", stderr);
        return 1;
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) != 0) {
        perror("PR_SET_NO_NEW_PRIVS");
        return 1;
    }
    long result = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER,
                          SECCOMP_FILTER_FLAG_TSYNC, &program);
    if (result != 0) {
        if (result < 0)
            perror("seccomp TSYNC");
        else
            fprintf(stderr, "seccomp TSYNC rejected thread %ld\n", result);
        return 1;
    }
    pthread_barrier_wait(&gate);
    if (pthread_join(worker, NULL) || !filter_works() || !worker_result) {
        fputs("Filter or no-new-privileges was ineffective\n", stderr);
        return 1;
    }
    puts("PASS seccomp-BPF, no-new-privileges, and TSYNC");
    return 0;
}

static int check_namespaces(void)
{
    int status;
    long child = syscall(SYS_clone, CLONE_NEWPID | CLONE_NEWNET | SIGCHLD,
                         0L, 0L, 0L, 0L);
    if (child < 0) {
        perror("clone PID and network namespaces");
        return 1;
    }
    if (child == 0)
        _exit(syscall(SYS_getpid) == 1 ? 0 : 1);
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0) {
        fputs("PID namespace child did not run as PID 1\n", stderr);
        return 1;
    }
    puts("PASS PID and network namespace creation");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "filter"))
        return check_filter();
    if (argc == 2 && !strcmp(argv[1], "namespaces"))
        return check_namespaces();
    fprintf(stderr, "Usage: %s filter|namespaces\n", argv[0]);
    return 2;
}
