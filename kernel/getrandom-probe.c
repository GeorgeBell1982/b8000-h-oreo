#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(void)
{
    unsigned char first[32];
    unsigned char second[32];
    unsigned char seed[1];

    if (syscall(SYS_getrandom, first, sizeof(first), 0) != sizeof(first)) {
        perror("blocking getrandom");
        return 1;
    }
    if (syscall(SYS_getrandom, second, sizeof(second), GRND_NONBLOCK) != sizeof(second)) {
        perror("nonblocking getrandom");
        return 1;
    }
    if (memcmp(first, second, sizeof(first)) == 0) {
        fputs("Repeated test output\n", stderr);
        return 1;
    }
    errno = 0;
    if (syscall(SYS_getrandom, seed, sizeof(seed), 0x80000000U) != -1 ||
        errno != EINVAL) {
        fputs("Unknown flag did not return EINVAL\n", stderr);
        return 1;
    }
    errno = 0;
    long length = syscall(SYS_getrandom, seed, sizeof(seed), GRND_NONBLOCK | GRND_RANDOM);
    if (length != sizeof(seed) && (length != -1 || errno != EAGAIN)) {
        perror("nonblocking entropy-limited getrandom");
        return 1;
    }
    puts("PASS getrandom, nonblocking mode, and flag handling");
    return 0;
}
