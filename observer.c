// Read-only observer for one fresh Bazel Linux sandbox.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct limit {
    const char *size;
    long seconds, mib, cores;
};
static const struct limit limits[] = {
    {"small", 5, 256, 1}, {"medium", 60, 1024, 2},
    {"large", 600, 4096, 3}, {"enormous", 3600, 16384, 4},
};

static void fail(const char *reason) {
    fprintf(stderr, "BUDGET INFRASTRUCTURE ERROR: %s\n", reason);
    exit(2);
}

static int open_file(int dir, const char *name) {
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC);
    if (fd < 0) fail(name);
    return fd;
}

static long counter(int fd, const char *key) {
    char buf[4096];
    ssize_t n = pread(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) fail("cannot read cgroup counters");
    buf[n] = 0;
    for (char *p = strtok(buf, "\n"); p; p = strtok(NULL, "\n")) {
        long value;
        if (!strncmp(p, key, strlen(key)) &&
            sscanf(p + strlen(key), "%ld", &value) == 1) return value;
    }
    fail(*key ? key : "missing numeric cgroup limit");
    return 0;
}

static int verify(const struct limit *limit) {
    char entry[PATH_MAX];
    FILE *membership = fopen("/proc/self/cgroup", "r");
    if (!membership || !fgets(entry, sizeof(entry), membership))
        fail("cannot read cgroup membership");
    fclose(membership);
    entry[strcspn(entry, "\n")] = 0;
    if (fnmatch("0::/*blaze_*_spawns.slice/sandbox_*.scope", entry, 0)) {
        fail("missing Bazel sandbox cgroup (check delegation)");
    }
    int mount = open_file(AT_FDCWD, "/sys/fs/cgroup");
    int dir = open_file(mount, entry + strlen("0::/"));
    close(mount);
    struct statvfs fs;
    if (fstatvfs(dir, &fs) || !(fs.f_flag & ST_RDONLY))
        fail("expected read-only cgroup mount");
    if (counter(open_file(dir, "memory.max"), "") != limit->mib * 1048576)
        fail("memory.max mismatch");
    if (counter(open_file(dir, "memory.swap.max"), "") != 0)
        fail("memory.swap.max mismatch");
    FILE *cpu = fdopen(open_file(dir, "cpu.max"), "r");
    long quota, period;
    if (!cpu || fscanf(cpu, "%ld %ld", &quota, &period) != 2 ||
        period <= 0 || quota != period * limit->cores) fail("cpu.max mismatch");
    fclose(cpu);
    return dir;
}

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void print_target(const char *s) {
    for (; *s; ++s) {
        if (*s == '"' || *s == '\\') putchar('\\');
        putchar(*s);
    }
}

int main(int argc, char **argv) {
    const char *size = getenv("TEST_SIZE"), *target = getenv("TEST_TARGET");
    if (argc < 2 || !target || !size) fail("missing test arguments");
    const struct limit *limit = NULL;
    for (size_t i = 0; i < sizeof(limits) / sizeof(*limits); ++i)
        if (!strcmp(size, limits[i].size)) limit = &limits[i];
    if (!limit) fail("unknown size");
    int dir = verify(limit);
    int stats = open_file(dir, "cpu.stat");
    long budget = limit->seconds * 1000000;
    double start = now();
    pid_t pid = fork();
    if (pid < 0) fail("fork");
    if (!pid) {
        if (setsid() < 0) _exit(126);
        execvp(argv[1], argv + 1);
        perror(argv[1]);
        _exit(127);
    }

    // Wake immediately on exit. Far from the limit, avoid periodic reads
    // until the configured CPU rate brings us within two 100 ms quota periods.
    struct pollfd child = {.fd = syscall(SYS_pidfd_open, pid, 0), .events = POLLIN};
    if (child.fd < 0) fail("pidfd_open");
    long used = counter(stats, "usage_usec ");
    while (used <= budget) {
        long delay = (budget - used) / (1000 * limit->cores) - 200;
        int ready = poll(&child, 1, delay > 2 ? delay : 2);
        if (ready > 0) break;
        if (ready < 0 && errno != EINTR) fail("poll");
        used = counter(stats, "usage_usec ");
    }
    if (used > budget && kill(-pid, SIGKILL) && errno != ESRCH) fail("killpg");
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) fail("waitpid");
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    used = counter(stats, "usage_usec ");
    long peak = counter(open_file(dir, "memory.peak"), "");
    long oom = counter(open_file(dir, "memory.events"), "oom_kill ");
    const char *result = oom ? "MEMORY" : used > budget ? "CPU" : code ? "FAIL" : "PASS";
    printf("BUDGET {\"target\":\"");
    print_target(target);
    printf("\",\"size\":\"%s\",\"wall_s\":%.6f,\"cpu_s\":%.6f,"
           "\"peak_mib\":%.2f,\"oom_kills\":%ld,\"exit\":%d,\"outcome\":\"%s\"}\n",
           size, now() - start, used / 1e6, peak / 1048576.0, oom, code, result);
    return oom || used > budget ? 1 : code < 0 ? 128 - code : code;
}
