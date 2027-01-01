/* SPDX-License-Identifier: MIT */
/* The part of Foundation and of the blocks' runtime that the plug-in and its tests use. Counting of references is done here and not in the runtime's library, so
 * that the thread sanitizer sees it. */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fake.h"

/* ---- mistakes and living objects ---- */

static atomic_uint wrongs, expected;
static atomic_bool on_purpose;
void fake_wrong(const char *format, ...) {
    char s[512];
    va_list a;
    va_start(a, format), vsnprintf(s, sizeof(s), format, a), va_end(a);
    atomic_fetch_add(&wrongs, 1);
    fprintf(stderr, "%s fake: %s\n", atomic_load(&on_purpose) ? "on purpose," : "FAIL", s);
}
unsigned fake_wrongs(void) { return atomic_load(&wrongs); }
void fake_expect_wrong(unsigned n) { atomic_fetch_add(&expected, n); }
void fake_on_purpose(bool y) { atomic_store(&on_purpose, y); }

struct head { /* before every object, a multiple of 16 bytes */
    struct head *next, *before;
    atomic_uint references;
    atomic_bool weak; /* somebody has a weak reference */
    uint32_t magic;
};
enum { LIVES = 0x11fe11fe, DEAD = 0xdeaddead };
static pthread_mutex_t living_lock = PTHREAD_MUTEX_INITIALIZER;
static struct head living = {&living, &living, 0, 0, 0};
_Static_assert(!(sizeof(struct head) % 16), "");
static struct head *head_of(id o) { return (struct head *)(void *)o - 1; }

static unsigned each_living(const char *prefix, bool print) {
    unsigned n = 0;
    pthread_mutex_lock(&living_lock);
    for (struct head *h = living.next; h != &living; h = h->next) {
        const char *const name = class_getName(object_getClass((id)(void *)(h + 1)));
        if (strncmp(name, prefix, strlen(prefix))) continue;
        n++;
        if (print) fprintf(stderr, "  lives: %s %p, %u references\n", name, (void *)(h + 1), atomic_load(&h->references));
    }
    pthread_mutex_unlock(&living_lock);
    return n;
}
unsigned fake_living(const char *prefix) { return each_living(prefix, false); }
void fake_print_living(const char *prefix) { each_living(prefix, true); }

/* ---- unknown methods ---- */

extern void (*(*__objc_msg_forward2)(id, SEL))(void);
static __thread const char *unknown_class, *unknown_method;
static void unknown(void) {
    fprintf(stderr, "FAIL fake: unrecognized selector: %s is sent to %s\n", unknown_method, unknown_class);
    abort();
}
static void (*forward(id o, SEL s))(void) {
    unknown_class = class_getName(object_getClass(o)), unknown_method = sel_getName(s);
    return unknown;
}
static void at_end(void) {
    const unsigned n = atomic_load(&wrongs), e = atomic_load(&expected);
    if (n == e) return;
    fprintf(stderr, "FAIL fake: %u rules broken, %u expected\n", n, e);
    fflush(NULL);
    _Exit(99);
}
extern char *program_invocation_short_name;
const char *getprogname(void) { return program_invocation_short_name; }
__attribute__((constructor)) static void begin(void) { __objc_msg_forward2 = forward, atexit(at_end); }

/* ---- autorelease pools: each thread has one from its first use on, which is emptied when it ends ---- */

struct pool { id *object; size_t count, room; };
static pthread_key_t pool_key;
static pthread_once_t pool_once = PTHREAD_ONCE_INIT;
static void pop_to(struct pool *p, size_t n) {
    while (p->count > n) [p->object[--p->count] release];
}
static void pool_end(void *x) {
    struct pool *const p = x;
    pthread_setspecific(pool_key, p); /* what is released may autorelease */
    pop_to(p, 0);
    pthread_setspecific(pool_key, NULL);
    free(p->object), free(p);
}
static void main_end(void) {
    struct pool *const p = pthread_getspecific(pool_key);
    if (p) pool_end(p);
}
static void pool_begin(void) { pthread_key_create(&pool_key, pool_end), atexit(main_end); }
static struct pool *pool(void) {
    pthread_once(&pool_once, pool_begin);
    struct pool *p = pthread_getspecific(pool_key);
    if (!p) p = calloc(1, sizeof(*p)), pthread_setspecific(pool_key, p);
    return p;
}
void *objc_autoreleasePoolPush(void) { return (void *)(pool()->count + 1); }
void objc_autoreleasePoolPop(void *to) {
    struct pool *const p = pool();
    if ((size_t)to - 1 > p->count) fake_wrong("an autorelease pool ends twice, or on another thread"); else pop_to(p, (size_t)to - 1);
}

/* ---- weak references: a list of all, as there are never many ---- */

struct weak { struct weak *next; id *at, to; };
static pthread_mutex_t weak_lock = PTHREAD_MUTEX_INITIALIZER;
static struct weak *weaks;
static struct weak **weak_at(id *at) { /* with the lock */
    struct weak **w = &weaks;
    while (*w && (*w)->at != at) w = &(*w)->next;
    return w;
}
id objc_storeWeak(id *at, id to) {
    pthread_mutex_lock(&weak_lock);
    struct weak **const w = weak_at(at);
    if (*w) { struct weak *const old = *w; *w = old->next, free(old); }
    if (to) {
        struct weak *const n = malloc(sizeof(*n));
        *n = (struct weak){weaks, at, to}, weaks = n;
        atomic_store(&head_of(to)->weak, true);
    }
    *at = to;
    pthread_mutex_unlock(&weak_lock);
    return to;
}
id objc_initWeak(id *at, id to) { return *at = nil, objc_storeWeak(at, to); }
void objc_destroyWeak(id *at) { objc_storeWeak(at, nil); }
id objc_loadWeakRetained(id *at) {
    pthread_mutex_lock(&weak_lock);
    id o = *at;
    if (o) { /* not if its last reference has just gone */
        atomic_uint *const r = &head_of(o)->references;
        unsigned n = atomic_load(r);
        while (n && !atomic_compare_exchange_weak(r, &n, n + 1)) {}
        if (!n) o = nil;
    }
    pthread_mutex_unlock(&weak_lock);
    return o;
}
id objc_loadWeak(id *at) { return [objc_loadWeakRetained(at) autorelease]; }
static void forget_weak(id o) {
    pthread_mutex_lock(&weak_lock);
    for (struct weak **w = &weaks; *w;) {
        struct weak *const x = *w;
        if (x->to == o) *x->at = nil, *w = x->next, free(x); else w = &x->next;
    }
    pthread_mutex_unlock(&weak_lock);
}

/* ---- NSObject ---- */

void *fake_allocate(Class c) {
    struct head *const h = calloc(1, sizeof(*h) + class_getInstanceSize(c));
    if (!h) abort();
    atomic_init(&h->references, 1), h->magic = LIVES;
    object_setClass((id)(void *)(h + 1), c);
    pthread_mutex_lock(&living_lock);
    h->next = &living, h->before = living.before, living.before->next = h, living.before = h;
    pthread_mutex_unlock(&living_lock);
    return h + 1;
}
unsigned fake_references(id o) { return atomic_load(&head_of(o)->references); }

#pragma clang diagnostic ignored "-Wobjc-root-class"
#pragma clang diagnostic ignored "-Wincomplete-implementation"
#pragma clang diagnostic ignored "-Wobjc-missing-super-calls"
@interface NSObject (More)
- (id)copyWithZone:(void *)z;
- (id)mutableCopyWithZone:(void *)z;
@end
void objc_removeAssociatedObjects(id o); /* the runtime's */
@implementation NSObject
+ (id)alloc { return fake_allocate((Class)self); }
+ (id)allocWithZone:(void *)z { return fake_allocate((Class)self); }
+ (id)new { return [[self alloc] init]; }
+ (Class)class { return (Class)self; }
+ (Class)superclass { return class_getSuperclass((Class)self); }
+ (id)retain { return self; }
+ (oneway void)release {}
+ (id)autorelease { return self; }
+ (BOOL)instancesRespondToSelector:(SEL)s { return class_respondsToSelector((Class)self, s); }
+ (BOOL)respondsToSelector:(SEL)s { return class_respondsToSelector(object_getClass((id)self), s); }
+ (BOOL)conformsToProtocol:(Protocol *)p {
    for (Class c = (Class)self; c; c = class_getSuperclass(c)) if (class_conformsToProtocol(c, p)) return YES;
    return NO;
}
+ (BOOL)isSubclassOfClass:(Class)k {
    for (Class c = (Class)self; c; c = class_getSuperclass(c)) if (c == k) return YES;
    return NO;
}
- (id)init { return self; }
- (id)self { return self; }
- (id)retain {
    struct head *const h = head_of(self);
    if (h->magic != LIVES || !atomic_fetch_add_explicit(&h->references, 1, memory_order_relaxed)) fprintf(stderr, "FAIL fake: a dead %s is retained\n", object_getClassName(self)), abort();
    return self;
}
- (oneway void)release {
    struct head *const h = head_of(self);
    const unsigned n = h->magic == LIVES ? atomic_fetch_sub_explicit(&h->references, 1, memory_order_acq_rel) : 0;
    if (!n || n > 1u << 30) fprintf(stderr, "FAIL fake: a dead %s is released\n", object_getClassName(self)), abort();
    if (n != 1) return;
    if (atomic_load(&h->weak)) forget_weak(self);
    [self dealloc];
}
- (id)autorelease {
    struct pool *const p = pool();
    if (p->count == p->room) p->object = realloc(p->object, (p->room = p->room * 2 + 64) * sizeof(id));
    p->object[p->count++] = self;
    return self;
}
- (NSUInteger)retainCount { return fake_references(self); }
- (void)dealloc {
    struct head *const h = head_of(self);
    if (atomic_load(&h->references)) fake_wrong("dealloc of a %s is called by hand", object_getClassName(self));
    pthread_mutex_lock(&living_lock);
    h->next->before = h->before, h->before->next = h->next;
    pthread_mutex_unlock(&living_lock);
    objc_removeAssociatedObjects(self);
    h->magic = DEAD;
    free(h);
}
- (Class)class { return object_getClass(self); }
- (Class)superclass { return class_getSuperclass(object_getClass(self)); }
- (BOOL)isKindOfClass:(Class)k { return [object_getClass(self) isSubclassOfClass:k]; }
- (BOOL)isMemberOfClass:(Class)k { return object_getClass(self) == k; }
- (BOOL)respondsToSelector:(SEL)s { return class_respondsToSelector(object_getClass(self), s); }
- (BOOL)conformsToProtocol:(Protocol *)p { return [object_getClass(self) conformsToProtocol:p]; }
- (void)doesNotRecognizeSelector:(SEL)s { forward(self, s), unknown(); }
- (id)performSelector:(SEL)s { return ((id(*)(id, SEL))class_getMethodImplementation(object_getClass(self), s))(self, s); }
- (BOOL)isEqual:(id)o { return self == o; }
- (NSUInteger)hash { return (NSUInteger)self >> 4; }
- (NSString *)description { return [NSString stringWithFormat:@"<%s: %p>", object_getClassName(self), (void *)self]; }
- (id)copy { return [self copyWithZone:NULL]; }
- (id)mutableCopy { return [self mutableCopyWithZone:NULL]; }
@end

/* ---- blocks: the layout is the ABI that clang documents ---- */

extern void *_NSConcreteStackBlock[], *_NSConcreteMallocBlock[], *_NSConcreteGlobalBlock[];
extern _Bool objc_create_block_classes_as_subclasses_of(Class super);
enum { B_COPY = 1 << 25, B_GLOBAL = 1 << 28, B_HEAP = 1 << 24, F_OBJECT = 3, F_BLOCK = 7, F_BYREF = 8, F_CALLER = 128 };
struct block { void *isa; int flags, reserved; void (*invoke)(void); struct { unsigned long reserved, size; void (*copy)(void *, void *), (*dispose)(void *); } *about; };
struct byref { void *isa; struct byref *to; int flags, size; void (*keep)(void *, void *), (*destroy)(void *); };
struct counted { atomic_uint references; uint32_t pad[3]; };
static struct counted *count_of(const void *p) { return (struct counted *)p - 1; }
static void *counted(size_t n, unsigned references) {
    struct counted *const c = malloc(sizeof(*c) + n);
    if (!c) abort();
    return atomic_init(&c->references, references), c + 1;
}
static bool dropped(const void *p) { return atomic_fetch_sub_explicit(&count_of(p)->references, 1, memory_order_acq_rel) == 1; }

/* What a block answers when it is an object: for instance as a property that is copied */
@interface FakeBlock : NSObject
@end
@implementation FakeBlock
+ (void)load { objc_create_block_classes_as_subclasses_of(self); } /* not in a constructor: there are no classes yet then */
- (id)copy { return _Block_copy(self); }
- (id)retain { return _Block_copy(self); }
- (oneway void)release { _Block_release(self); }
- (id)autorelease {
    struct pool *const p = pool();
    if (p->count == p->room) p->object = realloc(p->object, (p->room = p->room * 2 + 64) * sizeof(id));
    return p->object[p->count++] = self;
}
@end
void *_Block_copy(const void *from) {
    const struct block *const b = from;
    if (!b || b->flags & B_GLOBAL) return (void *)b;
    if (b->flags & B_HEAP) return atomic_fetch_add_explicit(&count_of(b)->references, 1, memory_order_relaxed), (void *)b;
    struct block *const n = counted(b->about->size, 1);
    memcpy(n, b, b->about->size);
    n->isa = _NSConcreteMallocBlock, n->flags |= B_HEAP;
    if (n->flags & B_COPY) n->about->copy(n, (void *)b);
    return n;
}
void _Block_release(const void *what) {
    struct block *const b = (struct block *)what;
    if (!b || b->flags & B_GLOBAL || !(b->flags & B_HEAP) || !dropped(b)) return;
    if (b->flags & B_COPY) b->about->dispose(b);
    free(count_of(b));
}
void _Block_object_assign(void *to, const void *from, const int kind) {
    if (kind & F_CALLER) { *(const void **)to = from; return; } /* inside a __block variable: not retained, without ARC */
    if ((kind & 15) == F_OBJECT) *(id *)to = [(id)from retain];
    else if ((kind & 15) == F_BLOCK) *(void **)to = _Block_copy(from);
    else if (kind & F_BYREF) {
        struct byref *const s = ((struct byref *)from)->to;
        if (s->flags & B_HEAP) { atomic_fetch_add_explicit(&count_of(s)->references, 1, memory_order_relaxed), *(void **)to = s; return; }
        struct byref *const n = counted(s->size, 2); /* the block's, and that of the function with the variable */
        memcpy(n, s, s->size);
        n->to = s->to = n, n->flags |= B_HEAP;
        if (s->flags & B_COPY) s->keep(n, s);
        *(void **)to = n;
    }
}
void _Block_object_dispose(const void *what, const int kind) {
    if (kind & F_CALLER) return;
    if ((kind & 15) == F_OBJECT) [(id)what release];
    else if ((kind & 15) == F_BLOCK) _Block_release(what);
    else if (kind & F_BYREF) {
        struct byref *const b = ((struct byref *)what)->to;
        if (!(b->flags & B_HEAP) || !dropped(b)) return;
        if (b->flags & B_COPY) b->destroy(b);
        free(count_of(b));
    }
}

/* ---- strings: UTF-8, as the compiler lays constant ones out ---- */

@interface NSString () {
@public
    const char *s_;
    unsigned n_;
}
@end
@interface NSString (More)
- (id)initWithFormat:(NSString *)f arguments:(va_list)a;
- (id)initWithBytes:(const void *)b length:(NSUInteger)n;
- (BOOL)isEqualToString:(NSString *)o;
@end
@implementation NSString
+ (id)string { return [[[self alloc] initWithBytes:"" length:0] autorelease]; }
+ (id)stringWithUTF8String:(const char *)s { return [[[self alloc] initWithBytes:s length:strlen(s)] autorelease]; }
+ (id)stringWithString:(NSString *)s { return [[[self alloc] initWithBytes:s->s_ length:s->n_] autorelease]; }
+ (id)stringWithFormat:(NSString *)f, ... {
    va_list a;
    va_start(a, f);
    id r = [[self alloc] initWithFormat:f arguments:a];
    va_end(a);
    return [r autorelease];
}
- (id)init { return [self initWithBytes:"" length:0]; }
- (id)initWithUTF8String:(const char *)s { return [self initWithBytes:s length:strlen(s)]; }
- (id)initWithBytes:(const void *)b length:(NSUInteger)n {
    if (!(self = [super init])) return nil;
    char *const s = malloc(n + 1);
    memcpy(s, b, n), s[n] = 0;
    return s_ = s, n_ = (unsigned)n, self;
}
- (id)initWithFormat:(NSString *)f, ... {
    va_list a;
    va_start(a, f);
    self = [self initWithFormat:f arguments:a];
    va_end(a);
    return self;
}
- (id)initWithFormat:(NSString *)f arguments:(va_list)given {
    char *all = NULL;
    size_t size = 0;
    FILE *const o = open_memstream(&all, &size);
    va_list a;
    va_copy(a, given);
    for (const char *p = f->s_; *p;) {
        if (*p != '%') { fputc(*p++, o); continue; }
        char one[32];
        size_t n = 0;
        int longs = 0;
        one[n++] = *p++;
        while (*p && n + 2 < sizeof(one) && strchr("-+ #0123456789.hlqzjt", *p)) {
            if (strchr("lqzjt", *p)) longs += *p == 'q' ? 2 : 1;
            one[n++] = *p == 'q' ? 'l' : *p;
            if (*p++ == 'q') one[n++] = 'l';
        }
        const char c = *p ? *p++ : '%';
        one[n++] = c, one[n] = 0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
#pragma clang diagnostic ignored "-Wformat-security"
        if (c == '%') fputc('%', o);
        else if (c == '@') { id x = va_arg(a, id); fputs(x ? [[x description] UTF8String] : "(null)", o); }
        else if (c == 's') fprintf(o, one, va_arg(a, const char *));
        else if (c == 'p') fprintf(o, one, va_arg(a, void *));
        else if (strchr("fFeEgGaA", c)) fprintf(o, one, va_arg(a, double));
        else if (longs) fprintf(o, one, va_arg(a, long long));
        else fprintf(o, one, va_arg(a, int));
#pragma clang diagnostic pop
    }
    va_end(a);
    fclose(o);
    self = [self initWithBytes:all length:size];
    return free(all), self;
}
- (void)dealloc { free((void *)s_), [super dealloc]; }
- (const char *)UTF8String { return s_; }
- (const char *)fileSystemRepresentation { return s_; }
- (const char *)cStringUsingEncoding:(NSUInteger)e { return s_; }
- (NSUInteger)length { return n_; }
- (NSUInteger)lengthOfBytesUsingEncoding:(NSUInteger)e { return n_; }
- (NSString *)description { return self; }
- (id)copyWithZone:(void *)z { return [self retain]; }
- (BOOL)isEqualToString:(NSString *)o { return o && n_ == o->n_ && !memcmp(s_, o->s_, n_); }
- (BOOL)isEqual:(id)o { return self == o || (o && [o isKindOfClass:[NSString class]] && [self isEqualToString:o]); }
- (NSInteger)compare:(NSString *)o { const int c = strcmp(s_, o->s_); return c < 0 ? -1 : c > 0; }
- (BOOL)hasPrefix:(NSString *)p { return !strncmp(s_, p->s_, p->n_); }
- (BOOL)hasSuffix:(NSString *)p { return n_ >= p->n_ && !strcmp(s_ + n_ - p->n_, p->s_); }
- (NSString *)stringByAppendingString:(NSString *)o { return [NSString stringWithFormat:@"%s%s", s_, o->s_]; }
- (NSString *)stringByAppendingPathComponent:(NSString *)o { return [NSString stringWithFormat:@"%s/%s", s_, o->s_]; }
- (NSUInteger)hash {
    NSUInteger h = 5381;
    for (unsigned i = 0; i < n_; i++) h = h * 33 ^ (unsigned char)s_[i];
    return h;
}
@end
@interface NSConstantString : NSString
@end
@implementation NSConstantString
- (id)retain { return self; }
- (oneway void)release {}
- (id)autorelease { return self; }
- (NSUInteger)retainCount { return ~0ul; }
- (void)dealloc {}
@end

/* ---- arrays, sets, dictionaries: short ones, searched from the beginning ---- */

static BOOL same(id a, id b) { return a == b || [a isEqual:b]; }
static _Thread_local unsigned long never_changes;
typedef struct { unsigned long state; id *items; unsigned long *changes; unsigned long extra[5]; } NSFastEnumerationState;

@interface NSArray () {
@public
    id *o_;
    NSUInteger n_, room_;
}
@end
@interface NSArray (More)
- (id)initWithObjects:(const id *)o count:(NSUInteger)n;
- (NSUInteger)indexOfObject:(id)x;
@end
static void array_add(NSArray *a, NSUInteger at, id x) {
    if (!x) fake_wrong("nil is put into an array");
    if (at > a->n_) { fake_wrong("place %lu in an array of %lu", at, a->n_); return; }
    if (a->n_ == a->room_) a->o_ = realloc(a->o_, (a->room_ = a->room_ * 2 + 4) * sizeof(id));
    memmove(a->o_ + at + 1, a->o_ + at, (a->n_++ - at) * sizeof(id));
    a->o_[at] = [x retain];
}
static void array_remove(NSArray *a, NSUInteger at) {
    if (at >= a->n_) { fake_wrong("place %lu in an array of %lu is removed", at, a->n_); return; }
    id x = a->o_[at];
    memmove(a->o_ + at, a->o_ + at + 1, (--a->n_ - at) * sizeof(id));
    [x release];
}
@implementation NSArray
+ (id)array { return [[[self alloc] init] autorelease]; }
+ (id)arrayWithObject:(id)x { return [self arrayWithObjects:&x count:1]; }
+ (id)arrayWithObjects:(const id *)o count:(NSUInteger)n { return [[[self alloc] initWithObjects:o count:n] autorelease]; }
+ (id)arrayWithArray:(NSArray *)a { return [[[self alloc] initWithObjects:a->o_ count:a->n_] autorelease]; }
- (id)initWithObjects:(const id *)o count:(NSUInteger)n {
    if ((self = [super init])) for (NSUInteger i = 0; i < n; i++) array_add(self, i, o[i]);
    return self;
}
- (id)initWithArray:(NSArray *)a { return [self initWithObjects:a->o_ count:a->n_]; }
- (void)dealloc {
    while (n_) array_remove(self, n_ - 1);
    free(o_), [super dealloc];
}
- (NSUInteger)count { return n_; }
- (id)objectAtIndex:(NSUInteger)i {
    if (i >= n_) fake_wrong("place %lu in an array of %lu is read", i, n_);
    return i < n_ ? o_[i] : nil;
}
- (id)objectAtIndexedSubscript:(NSUInteger)i { return [self objectAtIndex:i]; }
- (id)firstObject { return n_ ? o_[0] : nil; }
- (id)lastObject { return n_ ? o_[n_ - 1] : nil; }
- (NSUInteger)indexOfObject:(id)x {
    for (NSUInteger i = 0; i < n_; i++) if (same(o_[i], x)) return i;
    return (NSUInteger)__LONG_MAX__;
}
- (BOOL)containsObject:(id)x { return [self indexOfObject:x] < n_; }
- (BOOL)isEqual:(id)x {
    if (![x isKindOfClass:[NSArray class]] || [x count] != n_) return NO;
    for (NSUInteger i = 0; i < n_; i++) if (!same(o_[i], [x objectAtIndex:i])) return NO;
    return YES;
}
- (NSUInteger)hash { return n_; }
- (void)getObjects:(id *)to range:(NSRange)r { memcpy(to, o_ + r.location, r.length * sizeof(id)); }
- (id)copyWithZone:(void *)z { return [[NSArray alloc] initWithObjects:o_ count:n_]; }
- (id)mutableCopyWithZone:(void *)z { return [[NSMutableArray alloc] initWithObjects:o_ count:n_]; }
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id *)b count:(NSUInteger)room {
    if (s->state) return 0;
    return s->state = 1, s->items = o_, s->changes = &never_changes, n_;
}
- (NSString *)description { return [NSString stringWithFormat:@"(%lu objects)", n_]; }
@end
@implementation NSMutableArray
+ (id)arrayWithCapacity:(NSUInteger)n { return [self array]; }
- (id)initWithCapacity:(NSUInteger)n { return [self init]; }
- (void)addObject:(id)x { array_add(self, n_, x); }
- (void)insertObject:(id)x atIndex:(NSUInteger)i { array_add(self, i, x); }
- (void)removeObjectAtIndex:(NSUInteger)i { array_remove(self, i); }
- (void)removeLastObject { array_remove(self, n_ - 1); }
- (void)removeObject:(id)x {
    for (NSUInteger i = n_; i--;) if (same(o_[i], x)) array_remove(self, i);
}
- (void)removeAllObjects {
    while (n_) array_remove(self, n_ - 1);
}
- (void)addObjectsFromArray:(NSArray *)a {
    for (NSUInteger i = 0; i < a->n_; i++) array_add(self, n_, a->o_[i]);
}
- (void)replaceObjectAtIndex:(NSUInteger)i withObject:(id)x { array_add(self, i, x), array_remove(self, i + 1); }
- (void)setObject:(id)x atIndexedSubscript:(NSUInteger)i {
    if (i == n_) array_add(self, i, x); else array_add(self, i, x), array_remove(self, i + 1);
}
@end

@interface NSSet : NSObject {
@public
    NSMutableArray *a_;
}
@end
@implementation NSSet
+ (id)set { return [[[self alloc] init] autorelease]; }
- (id)init { return (self = [super init]) ? a_ = [NSMutableArray new], self : nil; }
- (void)dealloc { [a_ release], [super dealloc]; }
- (NSUInteger)count { return a_->n_; }
- (BOOL)containsObject:(id)x { return [a_ indexOfObject:x] < a_->n_; }
- (NSArray *)allObjects { return [NSArray arrayWithObjects:a_->o_ count:a_->n_]; }
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id *)b count:(NSUInteger)room { return [(id)a_ countByEnumeratingWithState:s objects:b count:room]; }
@end
@interface NSMutableSet : NSSet
@end
@implementation NSMutableSet
- (void)addObject:(id)x { if ([a_ indexOfObject:x] >= a_->n_) [a_ addObject:x]; }
- (void)removeObject:(id)x { [(id)a_ removeObject:x]; }
- (void)removeAllObjects { [a_ removeAllObjects]; }
@end

@interface NSDictionary () {
@public
    NSMutableArray *k_, *v_;
}
@end
@interface NSMutableDictionary : NSDictionary
- (void)setObject:(id)o forKey:(id)k;
@end
static void put(NSDictionary *d, id k, id v) {
    const NSUInteger i = [d->k_ indexOfObject:k];
    if (i < d->k_->n_) [(id)d->v_ replaceObjectAtIndex:i withObject:v];
    else {
        id c = [k copy];
        [d->k_ addObject:c], [d->v_ addObject:v], [c release];
    }
}
@implementation NSDictionary
+ (id)dictionary { return [[[self alloc] init] autorelease]; }
+ (id)dictionaryWithObjects:(const id *)o forKeys:(const id *)k count:(NSUInteger)n {
    NSDictionary *const d = [[[self alloc] init] autorelease];
    for (NSUInteger i = 0; i < n; i++) put(d, k[i], o[i]);
    return d;
}
+ (id)dictionaryWithObject:(id)o forKey:(id)k { return [self dictionaryWithObjects:&o forKeys:&k count:1]; }
- (id)init { return (self = [super init]) ? k_ = [NSMutableArray new], v_ = [NSMutableArray new], self : nil; }
- (void)dealloc { [k_ release], [v_ release], [super dealloc]; }
- (NSUInteger)count { return k_->n_; }
- (id)objectForKey:(id)k {
    const NSUInteger i = [k_ indexOfObject:k];
    return i < k_->n_ ? v_->o_[i] : nil;
}
- (id)objectForKeyedSubscript:(id)k { return [self objectForKey:k]; }
- (NSArray *)allKeys { return [NSArray arrayWithArray:k_]; }
- (NSArray *)allValues { return [NSArray arrayWithArray:v_]; }
- (id)copyWithZone:(void *)z { return [[NSDictionary dictionaryWithObjects:v_->o_ forKeys:k_->o_ count:k_->n_] retain]; }
- (id)mutableCopyWithZone:(void *)z { return [[NSMutableDictionary dictionaryWithObjects:v_->o_ forKeys:k_->o_ count:k_->n_] retain]; }
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)s objects:(id *)b count:(NSUInteger)room { return [(id)k_ countByEnumeratingWithState:s objects:b count:room]; }
@end
@implementation NSMutableDictionary
- (void)setObject:(id)o forKey:(id)k { put(self, k, o); }
- (void)setObject:(id)o forKeyedSubscript:(id)k { put(self, k, o); }
- (void)removeObjectForKey:(id)k {
    const NSUInteger i = [k_ indexOfObject:k];
    if (i < k_->n_) array_remove(k_, i), array_remove(v_, i);
}
- (void)removeAllObjects { [k_ removeAllObjects], [v_ removeAllObjects]; }
@end

/* ---- numbers, data, errors, places of files ---- */

@interface NSNumber () {
    long long i_;
    double d_;
}
@end
@implementation NSNumber
static id number(Class c, long long i, double d) {
    NSNumber *const n = [[c alloc] init];
    return n->i_ = i, n->d_ = d, [n autorelease];
}
#define NUMBER(name, type) \
    +(id)numberWith##name:(type)v { return number((Class)self, (long long)v, (double)v); }
NUMBER(UnsignedLongLong, unsigned long long) NUMBER(LongLong, long long) NUMBER(UnsignedInteger, NSUInteger) NUMBER(Integer, NSInteger)
NUMBER(UnsignedInt, unsigned) NUMBER(Int, int) NUMBER(Bool, BOOL) NUMBER(Double, double) NUMBER(Float, float)
- (unsigned long long)unsignedLongLongValue { return (unsigned long long)i_; }
- (long long)longLongValue { return i_; }
- (NSUInteger)unsignedIntegerValue { return (NSUInteger)i_; }
- (NSInteger)integerValue { return (NSInteger)i_; }
- (unsigned)unsignedIntValue { return (unsigned)i_; }
- (int)intValue { return (int)i_; }
- (BOOL)boolValue { return d_ != 0 || i_; }
- (double)doubleValue { return d_; }
- (float)floatValue { return (float)d_; }
- (BOOL)isEqual:(id)o { return [o isKindOfClass:[NSNumber class]] && ((NSNumber *)o)->i_ == i_ && ((NSNumber *)o)->d_ == d_; }
- (NSUInteger)hash { return (NSUInteger)i_; }
- (id)copyWithZone:(void *)z { return [self retain]; }
- (NSString *)description { return d_ == (double)i_ ? [NSString stringWithFormat:@"%lld", i_] : [NSString stringWithFormat:@"%g", d_]; }
@end

@interface NSData () {
    void *b_;
    NSUInteger n_;
}
@end
@interface NSData (More)
- (id)initWithBytes:(const void *)b length:(NSUInteger)n;
@end
@implementation NSData
+ (id)dataWithBytes:(const void *)b length:(NSUInteger)n { return [[[self alloc] initWithBytes:b length:n] autorelease]; }
- (id)initWithBytes:(const void *)b length:(NSUInteger)n {
    if ((self = [super init])) b_ = malloc(n ? n : 1), n_ = n, memcpy(b_, b, n);
    return self;
}
- (void)dealloc { free(b_), [super dealloc]; }
- (const void *)bytes { return b_; }
- (NSUInteger)length { return n_; }
- (BOOL)isEqual:(id)o { return [o isKindOfClass:[NSData class]] && [o length] == n_ && !memcmp([o bytes], b_, n_); }
- (NSUInteger)hash { return n_; }
- (id)copyWithZone:(void *)z { return [self retain]; }
@end

NSString *const NSLocalizedDescriptionKey = @"NSLocalizedDescription", *const NSUnderlyingErrorKey = @"NSUnderlyingError";
NSString *const NSLocalizedFailureReasonErrorKey = @"NSLocalizedFailureReason", *const NSPOSIXErrorDomain = @"NSPOSIXErrorDomain";
@interface NSError () {
    NSString *domain_;
    NSInteger code_;
    NSDictionary *info_;
}
@end
@interface NSError (More)
- (id)initWithDomain:(NSString *)d code:(NSInteger)c userInfo:(NSDictionary *)i;
@end
@implementation NSError
+ (id)errorWithDomain:(NSString *)d code:(NSInteger)c userInfo:(NSDictionary *)i { return [[[self alloc] initWithDomain:d code:c userInfo:i] autorelease]; }
- (id)initWithDomain:(NSString *)d code:(NSInteger)c userInfo:(NSDictionary *)i {
    if ((self = [super init])) domain_ = [d copy], code_ = c, info_ = [i copy];
    return self;
}
- (void)dealloc { [domain_ release], [info_ release], [super dealloc]; }
- (NSString *)domain { return domain_; }
- (NSInteger)code { return code_; }
- (NSDictionary *)userInfo { return info_; }
- (NSString *)localizedDescription {
    NSString *const s = [info_ objectForKey:NSLocalizedDescriptionKey];
    return s ? s : [NSString stringWithFormat:@"%@ error %ld", domain_, code_];
}
- (NSString *)description { return [NSString stringWithFormat:@"%@ %ld: %@", domain_, code_, [self localizedDescription]]; }
- (id)copyWithZone:(void *)z { return [self retain]; }
@end

@interface NSURL : NSObject {
    NSString *path_;
}
@end
@implementation NSURL
+ (id)fileURLWithPath:(NSString *)p {
    NSURL *const u = [[self new] autorelease];
    return u->path_ = [p copy], u;
}
- (void)dealloc { [path_ release], [super dealloc]; }
- (NSString *)path { return path_; }
- (const char *)fileSystemRepresentation { return [path_ UTF8String]; }
- (BOOL)isFileURL { return YES; }
@end
