/* SPDX-License-Identifier: MIT */
/* For commands_metal_test.m on macOS's own classes (commands_bases.sh): what the test asks of our stand-in for them, answered there. Objects are counted by putting a
 * function in front of the first and the last method of our classes.
 * The kernel is a stand-in there, too, and doesn't know IOSurface's events. So an event gets a number of the stand-in's in place of its port, and the values go to and fro:
 * what a program sets goes to the stand-in at once, and what the stand-in signals goes into the real event, whose listeners and waiting threads are macOS's. */
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "commands/objects.h"
#include "fake.h"
#include "fake_g57.h"

int backtrace(void **at, int n);
void backtrace_symbols_fd(void *const *at, int n, int fd);
typedef void (*method)(void);
void *class_getInstanceMethod(Class c, SEL s);
method method_getImplementation(void *m), method_setImplementation(void *m, method f);
id objc_initWeak(id *at, id o), objc_loadWeakRetained(id *at);
void objc_destroyWeak(id *at);
@interface NSObject (Count)
- (NSUInteger)retainCount;
@end

/* ---- what lives ---- */

static struct { const char *class, *first; method make, end; atomic_uint alive; } counted[] = {
    {"AstroG57Device", "initWithAcceleratorPort:"}, {"AstroG57Queue", "initWithDevice:descriptor:"}, {"AstroG57CommandBuffer", "initWithQueue:retainedReferences:"},
    {"AstroG57Fence", "initWithDevice:"}, {"AstroG57EventHandle", "init"},
};
enum { KINDS = sizeof(counted) / sizeof(*counted) };
static uint32_t kind(id o) {
    uint32_t i = 0;
    while (i < KINDS && strcmp(object_getClassName(o), counted[i].class)) i++;
    if (i == KINDS) fprintf(stderr, "FAIL counted as %s\n", object_getClassName(o)), _exit(3);
    return i;
}
static id makes(id o, SEL s, uintptr_t a, uintptr_t b) {
    const uint32_t i = kind(o);
    atomic_fetch_add(&counted[i].alive, 1);
    return ((id (*)(id, SEL, uintptr_t, uintptr_t))counted[i].make)(o, s, a, b);
}
static void ends(id o, SEL s) {
    const uint32_t i = kind(o);
    ((void (*)(id, SEL))counted[i].end)(o, s);
    atomic_fetch_sub(&counted[i].alive, 1);
}
unsigned fake_living(const char *prefix) {
    unsigned n = 0;
    for (uint32_t i = 0; i < KINDS; i++) if (!strncmp(counted[i].class, prefix, strlen(prefix))) n += atomic_load(&counted[i].alive);
    return n;
}
void fake_print_living(const char *prefix) {
    for (uint32_t i = 0; i < KINDS; i++) if (atomic_load(&counted[i].alive)) fprintf(stderr, "  lives: %u of %s\n", atomic_load(&counted[i].alive), counted[i].class);
}
unsigned fake_references(id o) { return (unsigned)[o retainCount]; }
unsigned fake_wrongs(void) { return 0; } /* macOS ends the program */
void fake_idle(void) { usleep(300000); } /* nobody can be asked there */

/* ---- events ---- */

@interface EventNumber : NSObject {
@public
    uint32_t number;
    id event; /* weak */
}
@end
static uint32_t (*real_port)(id, SEL);
static void (*real_set)(id, SEL, uint64_t);
atomic_uint commands_ports; /* how many events had a real port */
static void signalled(void *context, uint64_t value) {
    EventNumber *const n = context;
    const id e = objc_loadWeakRetained(&n->event);
    if (e && value != ~0ull) {
        real_set(e, @selector(setSignaledValue:), value);
        fake_event_listen(n->number, value + 1, signalled, n);
        [e release];
    } else {
        [e release], [n release]; /* the event is gone */
    }
}
@interface EventEnd : NSObject { @public uint32_t number; } @end /* goes with the event */
@implementation EventEnd
- (void)dealloc { fake_event_free(number), [super dealloc]; }
@end
@implementation EventNumber
- (void)dealloc { objc_destroyWeak(&event), [super dealloc]; }
@end
static const char key;
static uint32_t number_of(id e, SEL s) {
    EventEnd *x;
    @synchronized(e) {
        if (!(x = objc_getAssociatedObject(e, &key))) {
            if (real_port(e, s)) atomic_fetch_add(&commands_ports, 1);
            x = [EventEnd new], x->number = fake_event_new();
            EventNumber *const n = [EventNumber new];
            n->number = x->number, objc_initWeak(&n->event, e);
            objc_setAssociatedObject(e, &key, x, ASTRO_ASSOCIATION_RETAIN), [x release];
            fake_event_signal(x->number, [(_MTLSharedEvent *)e signaledValue]);
            fake_event_listen(x->number, [(_MTLSharedEvent *)e signaledValue] + 1, signalled, n);
        }
    }
    return x->number;
}
static void set_value(id e, SEL s, uint64_t v) {
    real_set(e, s, v);
    fake_event_signal(number_of(e, @selector(eventPort)), v);
}

/* Nothing there keeps a crash: say where it is. The addresses are for llvm-symbolizer or the linker's map, less the first one */
const void *_dyld_get_image_header(uint32_t i);
static void crashed(int number, void *info, void *context) {
    void *at[40];
    const uint64_t *const state = *(const uint64_t *const *)((const char *)context + 48) + 2; /* ucontext's registers: x0 to x28, fp, lr, sp, pc */
    fprintf(stderr, "FAIL signal %d, the program is at %p, pc %#llx, lr %#llx, x0 %#llx\n", number, _dyld_get_image_header(0), (unsigned long long)state[32], (unsigned long long)state[30], (unsigned long long)state[0]);
    backtrace_symbols_fd(at, backtrace(at, 40), 2);
    _exit(128 + number);
}

void commands_macos(void) {
    static const int numbers[] = {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGABRT};
    for (uint32_t i = 0; i < 5; i++) sigaction(numbers[i], &(struct sigaction){.sa_sigaction = (void (*)(int, siginfo_t *, void *))crashed, .sa_flags = SA_SIGINFO}, NULL);
    for (uint32_t i = 0; i < KINDS; i++) {
        const Class c = objc_getClass(counted[i].class);
        void *m;
        if (i == KINDS - 1) class_addMethod(c, @selector(init), class_getMethodImplementation(c, @selector(init)), "@@:"); /* NSObject's, or all of them were counted */
        m = class_getInstanceMethod(c, sel_registerName(counted[i].first)), counted[i].make = method_setImplementation(m, (method)makes);
        m = class_getInstanceMethod(c, @selector(dealloc)), counted[i].end = method_setImplementation(m, (method)ends);
    }
    const Class e = objc_getClass("_MTLSharedEvent");
    real_port = (uint32_t (*)(id, SEL))method_setImplementation(class_getInstanceMethod(e, @selector(eventPort)), (method)number_of);
    real_set = (void (*)(id, SEL, uint64_t))method_setImplementation(class_getInstanceMethod(e, @selector(setSignaledValue:)), (method)set_value);
}
