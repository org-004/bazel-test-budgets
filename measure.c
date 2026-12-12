// Time one invocation inside the sandbox, excluding Bazel and harness startup.
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    // Consume most of the shared small budget before timing a sleeping child.
    // wait4 excludes this preparation from the reported CPU and I/O.
    if (!strcmp(argv[1], "--near")) {
        if (argc < 3) return 2;
        ++argv;
        while ((double)clock() / CLOCKS_PER_SEC < 4.81) {}
    }
    double start = now_ms();
    pid_t child = fork();
    if (!child) {
        execv(argv[1], argv + 1);
        _exit(127);
    }
    struct rusage r;
    int status;
    if (child < 0 || wait4(child, &status, 0, &r) < 0) return 2;
    double cpu = (r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1000.0 +
                 (r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1000.0;
    printf("SAMPLE %.4f %.4f %ld %ld %ld %ld %ld\n", now_ms() - start, cpu,
           r.ru_maxrss, r.ru_inblock, r.ru_oublock, r.ru_nvcsw, r.ru_nivcsw);
    return status != 0;
}
