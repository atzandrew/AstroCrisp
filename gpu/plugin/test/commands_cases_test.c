/* SPDX-License-Identifier: MIT */
/* Cases that plans got wrong before (step 4's list of holes), and what random programs don't do: a GPU that is gone, a kernel without memory, levels, lives.
 * Over the strangest kernel, each in many orders */
#include "commands_kernel.h"

enum { R = G57_READS, W = G57_WRITES };
static struct step *new_step(struct buffer *b) { return &b->step[b->steps++]; }
static struct unit *work(struct buffer *b, uint32_t resource, uint32_t access) { /* access 0: uses nothing */
    struct unit *const u = &units[unit_count];
    *new_step(b) = (struct step){DO_UNIT, unit_count++, 0, 0};
    *u = (struct unit){.buffer = (uint32_t)(b - buffers), .step = b->steps - 1, .encoder = b->steps + 9, .jobs = true, .uses = access != 0};
    u->use[0] = (struct use){resource, access, 0, 4, false};
    return u;
}
static void waits(struct buffer *b, uint32_t e, uint64_t value) { *new_step(b) = (struct step){DO_WAIT, 0, e, value}; }
static void signals(struct buffer *b, uint32_t e, uint64_t value) { *new_step(b) = (struct step){DO_SIGNAL, 0, e, value}; }

/* A queue's later submission that has nothing to wait for must not stand for an earlier one */
static void b1(void) {
    struct buffer *const a = new_buffer(0);
    waits(a, 0, 1), work(a, 1, W);
    work(new_buffer(0), 0, 0);
    work(new_buffer(1), 1, R);
}
/* Signals in the queue's order, and not before what was written can be seen */
static void b2(void) {
    struct buffer *const a = new_buffer(0), *const b = new_buffer(0);
    work(a, 1, W), signals(a, 0, 1);
    waits(b, 0, 1), signals(b, 0, 2);
    signals(new_buffer(0), 0, 3);
}
/* One residency set in two queues, and the first one waits for the second */
static void b3(void) {
    struct buffer *const a = new_buffer(0), *const b = new_buffer(1);
    a->listed = b->listed = true;
    waits(a, 0, 1), work(a, 9, W);
    work(b, 10, W), signals(b, 0, 1);
}
/* What is only kept there doesn't give an order, between two queues where nothing is uncertain either */
static void b3_certain(void) {
    struct buffer *const a = new_buffer(0), *const b = new_buffer(1);
    a->listed = b->listed = true;
    work(a, 9, W), work(a, 1, W)->use[0].residency = true;
    work(b, 10, W), work(b, 1, W)->use[0].residency = true;
}
/* The same by a unit's own list: a heap */
static void b3_use(void) {
    struct buffer *const a = new_buffer(0), *const b = new_buffer(1);
    waits(a, 0, 1), work(a, 1, W)->use[0].residency = true;
    work(b, 1, W), signals(b, 0, 1);
}
/* Sent backwards, as the events say: the first one waits for what comes last. It is the resource that they share */
static void backwards(void) {
    for (uint32_t i = 0; i < 20; i++)
        for (uint32_t k = 3; k--;) {
            struct buffer *const b = new_buffer(k);
            const uint32_t n = 3 * i + k;
            if (n) waits(b, 0, n);
            work(b, 1, W), signals(b, 0, n + 1);
        }
}
/* B isn't certain when A is sent, and it is when C comes: C waits for both, in another queue and in B's own */
static void left_behind(void) {
    for (uint32_t k = 0; k < 2; k++) {
        struct buffer *const b = new_buffer(0);
        waits(b, k, 1), work(b, 1 + k, W);
        work(new_buffer(1), 1 + k, W);
        signals(new_buffer(2), k, 1);
        work(new_buffer(k ? 0 : 2), 1 + k, R);
        work(new_buffer(1), 1 + k, W);
    }
}
/* Scheduled is the last part, not the first */
static void b5(void) {
    struct buffer *const a = new_buffer(0);
    work(a, 1, W), waits(a, 0, 1), work(a, 2, W);
    signals(new_buffer(1), 0, 1);
}
/* Two units that both need something earlier, and not each other */
static void m1(void) {
    work(new_buffer(0), 1, W);
    struct buffer *const b = new_buffer(0);
    work(b, 0, 0), work(b, 1, R), work(b, 1, R);
}
/* One unit behind more queues than a submission can wait for, and behind more readers than stand with the resource */
static void m8(void) {
    for (uint32_t q = 1; q <= 40; q++) work(new_buffer(q), 1, R);
    work(new_buffer(0), 1, W);
    for (uint32_t q = 1; q <= 40; q++) work(new_buffer(q), 1, R);
}
/* More than the kernel takes of one queue, all behind an event that comes late */
static void m12(void) {
    for (uint32_t i = 0; i < 300; i++) {
        struct buffer *const b = new_buffer(i % 2);
        if (i < 2) waits(b, 0, 1);
        work(b, 1 + i % 3, i % 5 ? R : W);
    }
}
/* A read, another read in the next submission, and a write beside that one */
static void two_reads(void) {
    work(new_buffer(0), 1, R);
    struct buffer *const b = new_buffer(0);
    work(b, 1, R), work(b, 1, W);
}
/* The parts behind a failed one don't run, but signal; other command buffers go on */
static void failure(void) {
    struct buffer *const a = new_buffer(0);
    work(a, 1, W)->fails = true, signals(a, 0, 1), work(a, 1, W), signals(a, 0, 2);
    work(new_buffer(0), 1, R), work(new_buffer(1), 1, R);
}
static void (*const cases[])(void) = {b1, b2, b3, b3_use, b3_certain, b5, m1, m8, m12, two_reads, failure, backwards, left_behind};
static const char *const names[] = {"B1", "B2", "B3", "B3, a use", "B5", "M1", "M8", "M12", "two reads", "failure", "backwards", "left behind"};

static void settings(uint32_t seed) {
    seed_now = seed, chance_state = seed * 0x9e3779b97f4a7c15ull | 1;
    newest = any(2), full_every = memory_every = refuse_every = die_after = 0, no_memory = false;
}
/* M5: what is held back has a number all the same, so nothing that it uses is given to somebody else */
static void held_back(void) {
    struct g57m_commands *c[100];
    settings(1);
    new_events(), new_program(2);
    for (uint32_t i = 0; i < 2; i++) queues[i] = g57m_queue_make(&device, &queue_calls, NULL, false);
    const uint64_t before = g57m_given(&device);
    for (uint32_t i = 0; i < 100; i++) {
        struct buffer *const b = new_buffer(0);
        if (!i) waits(b, 0, 1);
        work(b, 1, W);
        encode(i), c[i] = b->commands;
    }
    g57m_submit(queues[0], c, 100);
    for (uint32_t i = 0; i < 100; i++) g57m_drop(c[i]);
    work(new_buffer(1), 2, W); /* something else ends meanwhile */
    encode(100), g57m_submit(queues[1], &buffers[100].commands, 1), g57m_drop(buffers[100].commands);
    for (uint32_t i = 0; i < 2000; i++) kernel_step(), usleep(10);
    CHECK(done_count == 1, "the other queue doesn't go on");
    CHECK(g57m_given(&device) == before + 101 && g57m_ended(&device) == before, "given %llu, ended %llu", (unsigned long long)(g57m_given(&device) - before), (unsigned long long)(g57m_ended(&device) - before));
    kernel_signal_event(0, 1);
    CHECK(finish(3000000), "it doesn't end");
    CHECK(g57m_ended(&device) == before + 101, "ended %llu", (unsigned long long)(g57m_ended(&device) - before));
    g57m_drop(queues[0]), g57m_drop(queues[1]), drop_events();
}

/* All that the kernel takes of one queue ends inside the call that fills it up, and the waiting thread doesn't see it: it sleeps, and nobody has told it yet of this queue.
 * So it is for the sender alone to find the room and go on. One command buffer with more parts than the kernel takes, as each one sent wakes that thread */
static void over_at_once(uint32_t seed) {
    enum { PARTS = ROOM / 2 };
    settings(seed);
    new_events(), new_program(1);
    struct g57m_queue *const q = queues[0] = g57m_queue_make(&device, &queue_calls, NULL, false);
    work(new_buffer(0), 1, W);
    encode(0), g57m_submit(q, &buffers[0].commands, 1), g57m_drop(buffers[0].commands);
    CHECK(finish(3000000), "the first one doesn't end");
    const struct g57m_waiter *const w = &device.order->waiter[q->id % G57M_QUEUES / G57M_QUEUES_EACH];
    bool asleep = false;
    for (const uint64_t until = g57m_now_us() + 10000000; !asleep && g57m_now_us() < until; usleep(asleep ? 0 : 20)) {
        pthread_mutex_lock(&device.order->lock);
        asleep = w->sleeps && !q->watch_end && !q->watch_admitted && q->read == q->given; /* only a kick wakes it now */
        pthread_mutex_unlock(&device.order->lock);
    }
    CHECK(asleep, "the waiting thread doesn't sleep");
    struct buffer *const b = new_buffer(0);
    for (uint32_t i = 0; i < PARTS; i++) work(b, 1, W), signals(b, 0, i + 1);
    encode(1);
    all_over_at = q->given + G57_UNFINISHED;
    g57m_submit(q, &b->commands, 1), g57m_drop(b->commands);
    all_over_at = 0;
    CHECK(q->given >= 1 + PARTS, "only %llu submissions", (unsigned long long)q->given);
    const bool good = finish(1000000);
    CHECK(good, "full, and over at once: %llu of %llu sent, and nobody sends the rest", (unsigned long long)q->sent, (unsigned long long)q->given);
    if (!good) exit(check_end("cases of commands")); /* the queue can't go any more */
    CHECK(event_value[0] == PARTS, "the last signal is %llu", (unsigned long long)event_value[0]);
    g57m_drop(q), drop_events();
}

/* M6, M7: who keeps what, and that nothing dies with a lock held: what dies here takes all of them */
static atomic_uint died;
static void dies(struct g57m_object *o) {
    struct g57m_queue *const q = g57m_queue_make(&device, &queue_calls, NULL, false);
    pthread_mutex_lock(&device.order->lock);
    pthread_mutex_unlock(&device.order->lock);
    struct g57m_piece piece;
    if (g57m_take(&device, G57M_TABLES, 64, 64, &piece)) g57m_give(&device, &piece);
    g57m_drop(q);
    atomic_fetch_add(&died, 1);
}
static void lives(bool retains) {
    struct g57m_object bound, ours;
    settings(2);
    new_events(), new_program(1), atomic_store(&died, 0);
    queues[0] = g57m_queue_make(&device, &queue_calls, NULL, false);
    struct buffer *const b = new_buffer(0);
    waits(b, 0, 1);
    b->commands = g57m_commands_make(queues[0], retains), b->commands->user = b;
    g57m_add_event(b->commands, events[0], 1, false);
    g57m_object_init(&bound, dies), g57m_object_init(&ours, dies);
    for (uint32_t i = 0; i < 1000; i++) g57m_commands_bind(b->commands, &bound), g57m_commands_keep(b->commands, &ours);
    CHECK(atomic_load(&bound.references) == 1u + retains && atomic_load(&ours.references) == 2, "%u and %u references", atomic_load(&bound.references), atomic_load(&ours.references));
    g57m_submit(queues[0], &b->commands, 1);
    g57m_drop(b->commands), g57m_drop(queues[0]);
    g57m_drop(&bound), g57m_drop(&ours); /* the program lets go of everything after commit */
    CHECK(atomic_load(&died) == (retains ? 0u : 1u), "%u are gone before the end", atomic_load(&died));
    kernel_signal_event(0, 1);
    CHECK(finish(3000000), "it doesn't end");
    CHECK(atomic_load(&died) == 2, "%u of 2 are gone after the end", atomic_load(&died));
    drop_events();
}
/* One that never gets to the queue gives everything back as well */
static void never_sent(void) {
    struct g57m_object bound;
    struct g57m_queue *const q = g57m_queue_make(&device, &queue_calls, NULL, false);
    struct g57m_commands *const c = g57m_commands_make(q, true);
    atomic_store(&died, 0);
    g57m_object_init(&bound, dies), g57m_commands_bind(c, &bound), g57m_drop(&bound);
    g57m_drop(q), g57m_drop(c);
    CHECK(atomic_load(&died) == 1, "%u are gone", atomic_load(&died));
}

/* The GPU goes at any moment: everybody hears of every command buffer once, in order, and is told to raise the signals */
static void gone(uint32_t seed) {
    settings(seed);
    random_program(1 + any(80), 1 + any(4));
    new_events();
    die_after = 1 + any(300), world_gone = false;
    const uint32_t count = buffer_count;
    for (uint32_t i = 0; i < queue_count; i++) queues[i] = g57m_queue_make(&device, &queue_calls, NULL, queue_alone[i]);
    for (uint32_t i = 0; i < queue_count * FENCES; i++) fences[i / FENCES][i % FENCES] = g57m_fence_make();
    for (uint32_t i = 0; i < count; i++) encode(i);
    for (uint32_t i = 0; i < count; i++) {
        pthread_mutex_lock(&world);
        buffers[i].sent_time = ++now, look_ahead(i);
        pthread_mutex_unlock(&world);
        g57m_submit(queues[buffers[i].queue], &buffers[i].commands, 1), g57m_drop(buffers[i].commands);
        for (uint32_t k = any(8); k; k--) kernel_step();
    }
    for (uint32_t i = 0; i < 400; i++) kernel_step();
    const bool good = finish(3000000);
    RIGHT(good, "%u of %u command buffers never end", buffer_count - done_count, buffer_count);
    if (!good) show_stuck();
    for (uint32_t i = 0; i < queue_count; i++) g57m_drop(queues[i]);
    for (uint32_t i = 0; i < queue_count * FENCES; i++) g57m_drop(fences[i / FENCES][i % FENCES]);
    drop_events();
}
/* The kernel has no memory for work, and that doesn't change: it ends with an error, its signals come, and what stands behind it goes on */
static void without_memory(void) {
    settings(3);
    new_events(), new_program(2);
    struct buffer *const a = new_buffer(0), *const b = new_buffer(1);
    work(a, 1, W), signals(a, 0, 1), work(a, 1, W);
    waits(b, 0, 1), signals(b, 1, 1);
    a->refused = no_memory = true;
    simulate();
    run_program();
    CHECK(a->end.error == G57M_NO_MEMORY && !b->end.error, "errors %u and %u", a->end.error, b->end.error);
    CHECK(event_value[1] == 1, "the signal behind it: %llu", (unsigned long long)event_value[1]);
    drop_events(), no_memory = false;
}
static void levels(void) {
    for (uint32_t i = 0; i < 8; i++) {
        const enum g57_priority asked = (enum g57_priority)(i % 3);
        may_be_high = i >= 4;
        settings(4 + i);
        new_events(), new_program(1);
        struct g57m_queue *const q = queues[0] = g57m_queue_make(&device, &queue_calls, NULL, false);
        CHECK(g57m_queue_priority(q, G57_BACKGROUND) && g57m_queue_priority(q, asked), "the level can't be set");
        work(new_buffer(0), 1, W);
        encode(0);
        CHECK(g57m_commands_priority(buffers[0].commands) == asked, "the command buffer says %u", g57m_commands_priority(buffers[0].commands));
        CHECK(!g57m_queue_priority(q, (enum g57_priority)((asked + 1) % 3)) && g57m_queue_priority(q, asked), "it changes after encoders have asked for it");
        g57m_submit(q, &buffers[0].commands, 1);
        const uint32_t has = line[handle[q->handle].at]->priority, right = asked == G57_HIGHEST_PRIORITY && !may_be_high ? G57_NORMAL : asked;
        CHECK(has == right, "the kernel's queue has %u, not %u", has, right);
        g57m_drop(buffers[0].commands), finish(3000000), g57m_drop(q), drop_events();
    }
    may_be_high = false;
}

int main(void) {
    if (!open_all()) return 2;
    for (uint32_t i = 0; i < sizeof(cases) / sizeof(*cases); i++)
        for (uint32_t n = 0; n < (cases[i] == m12 ? 40 : 300); n++) {
            settings(1000 * i + n + 1);
            uint32_t over = 0;
            new_program(QUEUES);
            cases[i]();
            for (uint32_t q = 0; q < QUEUES; q++) over = in_queue[q] ? q + 1 : over;
            queue_count = over;
            simulate();
            CHECK((cases[i] != b3 && cases[i] != b3_use) || !cpu_value[0], "B3 isn't a correct program here");
            new_events();
            const bool good = run_program();
            CHECK(good, "case %s", names[i]);
            if (!good) return check_end("cases of commands");
            drop_events();
        }
    for (uint32_t i = 0; i < 20; i++) over_at_once(i + 1);
    held_back(), lives(true), lives(false), never_sent(), without_memory(), levels();
    close_all();
    for (uint32_t i = 0; i < 2000 && !atomic_load(&checks_failed); i++) {
        dead = world_gone = false;
        if (!open_all()) return 2;
        gone(50000 + i), close_all();
    }
    return check_end("cases of commands");
}
