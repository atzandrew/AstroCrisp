/* SPDX-License-Identifier: MIT */
/* Runs the tests and counts.
 *   metal_test [--bundle PATH | --any] [--times N] [TEST ...]      all tests without a name
 *   metal_test --names
 * Without an option the device is what every program gets, and it is an error if there is none. --bundle takes the driver's bundle itself, before the system knows it. --any is content with the first device
 * that there is at all, and says so. Every test is a process of its own with 60 seconds, as Metal ends a program that uses it in a way it does not know. The last line counts. */
#include "test.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;
int _NSGetExecutablePath(char *to, unsigned *size);
int posix_spawnattr_set_registered_ports_np(posix_spawnattr_t *a, const unsigned *ports, unsigned count); /* the child finds them with mach_ports_lookup */

id device, queue;
int part;
const char *running = "device";
char **proof;
static int bad, any;
static const char *bundle, *self_path;
static const struct test *const lists[] = {basic_tests, order_tests, memory_tests, drawing_tests, feature_tests, claim_tests};

/* ---- in a test's process ---- */

static int claimed(const char *names) { /* does the device say YES to one of them? What is no question by name is asked for by everybody, unless there is one beside it */
    char one[100];
    int asked = 0;
    while (*names) {
        size_t n = strcspn(names, " ");
        snprintf(one, sizeof(one), "%.*s", (int)n, names);
        names += n + strspn(names + n, " ");
        const SEL s = sel_registerName(one);
        if (strncmp(one, "supports", 8) && strncmp(one, "is", 2) && strncmp(one, "are", 3)) continue;
        asked = 1;
        if ([device respondsToSelector:s] && ((_Bool (*)(id, SEL))objc_msgSend)(device, s)) return 1;
    }
    return !asked;
}
void result(int ok, const char *claims, const char *format, ...) {
    char text[600];
    va_list a;
    va_start(a, format);
    vsnprintf(text, sizeof(text), format, a);
    va_end(a);
    const char *const is = ok ? "ok " : claims && !claimed(claims) ? "not" : "OFF";
    printf("%s %s: %s%s%s%s\n", is, running, text, claims ? " {" : "", claims ? claims : "", claims ? "}" : "");
    fflush(0);
    if (*is == 'O') __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
}
static int find_device(void) {
    if (bundle) {
        id error = nil, b = [(id)objc_getClass("NSBundle") bundleWithPath:string(bundle)];
        if (![b loadAndReturnError:&error]) { CHECK(0, "the bundle %s: %s", bundle, why(error)); return 0; }
        const unsigned service = IOServiceGetMatchingService(0, IOServiceMatching("AstroMaliG57"));
        device = [[(id)[b principalClass] alloc] initWithAcceleratorPort:service];
        if (!device) CHECK(0, "the bundle's class %s makes no device; the kernel's service is %s", class_getName([b principalClass]), service ? "there" : "missing");
        if (device) [MTLCopyAllDevices() release], MTLAddDevice(device); /* the list has to be there first. As Metal does with a bundle that it has found itself: only this fills in the limits */
        return device != nil;
    }
    device = MTLCreateSystemDefaultDevice();
    if (device) return 1;
    id all = MTLCopyAllDevices();
    if (any && [all count]) { device = [all firstObject]; return 1; }
    CHECK(0, "no default device: main display %u, %lu devices at all", CGMainDisplayID(), [all count]);
    return 0;
}
static const struct test *find(const char *name) {
    for (unsigned l = 0; l < COUNT(lists); l++) for (const struct test *t = lists[l]; t->name; t++) if (!strcmp(t->name, name)) return t;
    return NULL;
}
static char **proof_from(int fd) { /* what has been shown so far, line by line */
    size_t n = 0, room = 1 << 16;
    char *text = malloc(room), **lines = NULL;
    for (long r; (r = read(fd, text + n, room - n - 1)) > 0;) if ((n += (size_t)r) + 1 >= room) text = realloc(text, room *= 2);
    text[n] = 0;
    unsigned count = 0;
    for (char *l = text; *l;) {
        char *const end = strchr(l, '\n');
        if (!end) break;
        *end = 0, lines = realloc(lines, (count + 2) * sizeof(*lines)), lines[count++] = l, lines[count] = NULL, l = end + 1;
    }
    return lines;
}
static int one(const char *name, int which) {
    void *pool = objc_autoreleasePoolPush();
    const struct test *const t = find(name);
    running = name, part = which;
    if (!t || !find_device()) return 1;
    if (t->run == claim_tests[0].run) proof = proof_from(0);
    queue = [device newCommandQueue];
    need(queue, "a queue", nil);
    t->run();
    objc_autoreleasePoolPop(pool);
    return bad != 0;
}

/* ---- processes ---- */

static int start(const char *const *arguments, const unsigned *ports, unsigned count, int input, int *out) {
    int ends[2], pid = -1;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    if (pipe(ends)) return -1;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
    posix_spawn_file_actions_adddup2(&actions, ends[1], 2);
    if (input >= 0) posix_spawn_file_actions_adddup2(&actions, input, 0);
    posix_spawn_file_actions_addclose(&actions, ends[0]);
    posix_spawnattr_init(&attributes);
    if (count && posix_spawnattr_set_registered_ports_np(&attributes, ports, count)) { close(ends[0]), close(ends[1]); return -1; }
    const int error = posix_spawn(&pid, self_path, &actions, &attributes, (char *const *)arguments, environ);
    posix_spawn_file_actions_destroy(&actions), posix_spawnattr_destroy(&attributes);
    close(ends[1]), *out = ends[0];
    if (!error) return pid;
    close(ends[0]), *out = -1;
    return -1;
}
int spawn(const char *what, const unsigned *ports, unsigned count, int *out) {
    const char *a[8] = {self_path};
    int n = 1;
    if (bundle) a[n++] = "--bundle", a[n++] = bundle;
    if (any) a[n++] = "--any";
    a[n++] = "--other", a[n++] = what;
    return start(a, ports, count, -1, out);
}
void kill_now(int pid) { kill(pid, SIGKILL); }
uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}
void sleep_ms(unsigned ms) { usleep(ms * 1000); }
int ended(int pid, int seconds) {
    const uint64_t until = now_ns() + (uint64_t)seconds * 1000000000;
    for (int s;;) {
        if (waitpid(pid, &s, WNOHANG) == pid) return s;
        if (now_ns() > until) { kill(pid, SIGKILL), waitpid(pid, &s, 0); return -1; }
        sleep_ms(5);
    }
}

/* ---- the one who starts them all ---- */

struct shown { char name[90]; int ok, off; } shown[1000];
static unsigned shown_count, right, wrong, not_there, crashed;
static void show(const char *line, int ok) { /* "... {a b}" */
    const char *p = strrchr(line, '{');
    if (!p) return;
    while (*p && *p != '}') {
        const size_t n = strcspn(++p, " }");
        unsigned i = 0;
        while (i < shown_count && (strncmp(shown[i].name, p, n) || shown[i].name[n])) i++;
        if (i == COUNT(shown) || n >= sizeof(shown->name)) return;
        if (i == shown_count) shown_count++, snprintf(shown[i].name, sizeof(shown->name), "%.*s", (int)n, p);
        if (ok) shown[i].ok++; else shown[i].off++;
        p += n;
    }
}
static void hear(const char *line) {
    printf("%s\n", line);
    if (!strncmp(line, "ok  ", 4)) right++, show(line, 1);
    else if (!strncmp(line, "OFF ", 4)) wrong++, show(line, 0);
    else if (!strncmp(line, "not ", 4)) not_there++, show(line, 0);
}
static void run(const struct test *t, int which, int complete) {
    char number[12], line[1024];
    const char *a[8] = {self_path};
    int n = 1, out, input = -1, ends[2], full = 0;
    size_t have = 0;
    const int seconds = (t->seconds ? t->seconds : 60) * (getenv("SLOW") ? atoi(getenv("SLOW")) : 1); /* stress.sh: many at once */
    if (bundle) a[n++] = "--bundle", a[n++] = bundle;
    if (any) a[n++] = "--any";
    snprintf(number, sizeof(number), "%d", which);
    a[n++] = "--one", a[n++] = t->name, a[n++] = number;
    if (t->run == claim_tests[0].run && !pipe(ends)) { /* what has been shown is less than a pipe holds only if it is read at the same time: the child reads first of all */
        input = ends[0];
        fcntl(ends[1], F_SETFD, FD_CLOEXEC);
    }
    const unsigned before = right + wrong + not_there, wrong_before = wrong;
    const uint64_t from = now_ns(), until = from + (uint64_t)seconds * 1000000000;
    const int pid = start(a, NULL, 0, input, &out);
    if (input >= 0) {
        close(input);
        for (unsigned i = 0; complete && i < shown_count; i++) if (dprintf(ends[1], "%s %s\n", shown[i].off ? "OFF" : "ok", shown[i].name) < 0) break;
        close(ends[1]);
    }
    if (pid < 0) { wrong++, printf("OFF %s: it can't be started\n", t->name); return; }
    for (;;) { /* until all who hold the pipe are gone, or the time is over */
        struct pollfd p = {out, POLLIN, 0};
        const uint64_t now = now_ns();
        if (now >= until) { full = 1; break; }
        if (poll(&p, 1, (int)((until - now) / 1000000) + 1) <= 0) continue;
        const long got = read(out, line + have, sizeof(line) - 1 - have);
        if (got <= 0) break;
        have += (size_t)got, line[have] = 0;
        char *l = line, *end;
        while ((end = strchr(l, '\n'))) *end = 0, hear(l), l = end + 1;
        have -= (size_t)(l - line);
        if (have == sizeof(line) - 1) have = 0; /* no line of ours */
        memmove(line, l, have + 1);
    }
    close(out);
    int status = 0;
    if (full) kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    if (full) crashed++, wrong++, printf("OFF %s: not done after %d seconds\n", t->name, seconds);
    else if (WIFSIGNALED(status)) crashed++, wrong++, printf("OFF %s: ended by signal %d\n", t->name, WTERMSIG(status));
    else if (WEXITSTATUS(status) > 1) crashed++, wrong++, printf("OFF %s: ended with %d\n", t->name, WEXITSTATUS(status));
    else if (before == right + wrong + not_there) wrong++, printf("OFF %s: said nothing\n", t->name); /* a test that checks nothing is none */
    else if (status && wrong == wrong_before) wrong++, printf("OFF %s: ended with 1 and said nothing of it\n", t->name);
}

int main(int argc, char **argv) {
    static char path[1024];
    unsigned size = sizeof(path);
    self_path = _NSGetExecutablePath(path, &size) ? argv[0] : path;
    int a = 1, times = 1;
    for (; a < argc && argv[a][0] == '-'; a++) {
        if (!strcmp(argv[a], "--bundle") && a + 1 < argc) bundle = argv[++a];
        else if (!strcmp(argv[a], "--any")) any = 1;
        else if (!strcmp(argv[a], "--times") && a + 1 < argc) times = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--names")) {
            for (unsigned l = 0; l < COUNT(lists); l++) for (const struct test *t = lists[l]; t->name; t++) printf("%s\n", t->name);
            return 0;
        } else if (!strcmp(argv[a], "--one") && a + 2 < argc) return one(argv[a + 1], atoi(argv[a + 2]));
        else if (!strcmp(argv[a], "--other") && a + 1 < argc) {
            void *pool = objc_autoreleasePoolPush();
            running = argv[a + 1];
            for (unsigned i = 0; other_names[i]; i++) if (!strcmp(other_names[i], argv[a + 1])) {
                if (!find_device()) return 1;
                queue = [device newCommandQueue], others[i]();
                objc_autoreleasePoolPop(pool);
                return bad != 0;
            }
            return 1;
        } else { printf("metal_test [--bundle PATH | --any] [--times N] [TEST ...], or metal_test --names\n"); return 2; }
    }
    signal(SIGPIPE, SIG_IGN);
    for (int i = a; i < argc; i++) if (!find(argv[i])) { printf("there is no test %s\n", argv[i]); return 2; }
    void *pool = objc_autoreleasePoolPush();
    if (!find_device()) { printf("0 passed, 1 failed: no device\n"); return 1; }
    printf("    device %s, %s\n", [[device name] UTF8String], bundle ? "from the bundle itself" : any ? "the first of all, which may be no default device" : "the system's default");
    fflush(0);
    [device release], device = nil;
    objc_autoreleasePoolPop(pool);
    const uint64_t from = now_ns();
    for (int round = 0; round < times; round++) {
        shown_count = 0, memset(shown, 0, sizeof(shown));
        for (unsigned l = 0; l < COUNT(lists); l++) for (const struct test *t = lists[l]; t->name; t++) {
            int wanted = a == argc;
            for (int i = a; i < argc; i++) wanted |= !strcmp(argv[i], t->name);
            for (int p = 0; wanted && p < (t->parts ? t->parts : 1); p++) run(t, p, a == argc);
        }
    }
    printf("%u passed, %u failed (%u of them ended or hung), %u not offered and not right either, %lu s\n", right, wrong, crashed, not_there, (unsigned long)((now_ns() - from) / 1000000000));
    return wrong != 0;
}
