// Read-only observer for one fresh Bazel Linux sandbox.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <string_view>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <iterator>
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

using namespace std::chrono;

struct limit {
    const char *size;
    seconds budget;
    long mib, cores;
};
static constexpr limit limits[] = {
    {"small", 5s, 256, 1}, {"medium", 60s, 1024, 2},
    {"large", 600s, 4096, 3}, {"enormous", 3600s, 16384, 4},
};

[[noreturn]] static void fail(const char *reason) {
    fprintf(stderr, "BUDGET INFRASTRUCTURE ERROR: %s\n", reason);
    exit(2);
}

class File {
    int fd;
public:
    explicit File(int fd) : fd(fd) {
        if (fd < 0) fail("invalid descriptor");
    }
    File(int dir, const char *name) : fd(openat(dir, name, O_RDONLY | O_CLOEXEC)) {
        if (fd < 0) fail(name);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { close(fd); }
    int get() const { return fd; }
};

static std::string_view read_text(const File& file, char (&buf)[4096]) {
    auto n = pread(file.get(), buf, sizeof(buf) - 1, 0);
    if (n <= 0) fail("cannot read cgroup file");
    buf[n] = 0;
    return {buf, static_cast<size_t>(n)};
}

static long number(std::string_view text) {
    long value;
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end) fail("invalid cgroup value");
    return value;
}

static std::string_view prefix(std::string_view text, size_t length) {
    return {text.data(), std::min(text.size(), length)};
}

static long counter(const File& file, std::string_view key = {}) {
    char buf[4096];
    auto text = read_text(file, buf);
    while (!text.empty()) {
        auto line = prefix(text, text.find('\n'));
        if (line.starts_with(key)) {
            line.remove_prefix(key.size());
            return number(line);
        }
        if (line.size() == text.size()) break;
        text.remove_prefix(line.size() + 1);
    }
    fail("missing counter");
}

static void verify(int dir, const limit& policy) {
    struct statvfs fs;
    if (fstatvfs(dir, &fs) || !(fs.f_flag & ST_RDONLY))
        fail("expected read-only cgroup mount");
    if (counter(File(dir, "memory.max")) != policy.mib * 1048576)
        fail("memory.max mismatch");
    if (counter(File(dir, "memory.swap.max")) != 0)
        fail("memory.swap.max mismatch");
    char buf[4096];
    auto text = read_text(File(dir, "cpu.max"), buf);
    text = prefix(text, text.find('\n'));
    auto split = text.find(' ');
    if (split == text.npos) fail("cpu.max format");
    auto quota = number(prefix(text, split));
    text.remove_prefix(split + 1);
    auto period = number(text);
    if (period <= 0 || quota != period * policy.cores)
        fail("cpu.max mismatch");
}

static File sandbox() {
    char buf[4096];
    auto path = read_text(File(AT_FDCWD, "/proc/self/cgroup"), buf);
    buf[prefix(path, path.find('\n')).size()] = 0;
    if (fnmatch("0::/*blaze_*_spawns.slice/sandbox_*.scope", buf, 0))
        fail("missing Bazel sandbox cgroup (check delegation)");
    File mount(AT_FDCWD, "/sys/fs/cgroup");
    return File(mount.get(), buf + strlen("0::/"));
}

static nanoseconds monotonic() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return seconds(ts.tv_sec) + nanoseconds(ts.tv_nsec);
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
    auto policy = std::ranges::find(limits, std::string_view(size), &limit::size);
    if (policy == std::end(limits)) fail("unknown size");
    auto group = sandbox();
    int dir = group.get();
    verify(dir, *policy);
    File stats(dir, "cpu.stat");
    auto usage = [&] { return microseconds(counter(stats, "usage_usec ")); };
    auto budget = policy->budget;
    auto start = monotonic();
    pid_t pid = fork();
    if (pid < 0) fail("fork");
    if (!pid) {
        if (setsid() < 0) _exit(126);
        execvp(argv[1], argv + 1);
        perror(argv[1]);
        _exit(127);
    }

    // Wait for exit or the projected exhaustion time at full quota.
    // The 500 ms floor limits wakeups. Final accounting still checks every exit.
    File handle(syscall(SYS_pidfd_open, pid, 0));
    pollfd child{handle.get(), POLLIN, 0};
    auto used = usage();
    while (used <= budget) {
        auto delay = std::max(500ms, duration_cast<milliseconds>((budget - used) / policy->cores));
        int ready = poll(&child, 1, delay.count());
        if (ready > 0) break;
        if (ready < 0 && errno != EINTR) fail("poll");
        used = usage();
    }
    if (used > budget && kill(-pid, SIGKILL) && errno != ESRCH) fail("killpg");
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) fail("waitpid");
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    used = usage();
    long peak = counter(File(dir, "memory.peak"));
    long oom = counter(File(dir, "memory.events"), "oom_kill ");
    const char *result = oom ? "MEMORY" : used > budget ? "CPU" : code ? "FAIL" : "PASS";
    printf("BUDGET {\"target\":\"");
    print_target(target);
    printf("\",\"size\":\"%s\",\"wall_s\":%.6f,\"cpu_s\":%.6f,"
           "\"peak_mib\":%.2f,\"oom_kills\":%ld,\"exit\":%d,\"outcome\":\"%s\"}\n",
           size, duration<double>(monotonic() - start).count(), duration<double>(used).count(), peak / 1048576.0, oom, code, result);
    return oom || used > budget ? 1 : code < 0 ? 128 - code : code;
}
