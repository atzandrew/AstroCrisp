/* SPDX-License-Identifier: MIT */
/* Random programs for commands/ in plain C, and a simple model of what Metal promises them. Two kernels stand below it: the fast one in commands_order_test.c, and
 * our real scheduler in commands_sched_test.c.
 *
 * The model is written from Metal's rules and knows nothing of submissions. A program is a list of command buffers on some queues. A unit may begin when
 *   - all units before it in the order of submission that touch the same tracked root are over, unless both only read, or one of two queues wants no such order,
 *     or the other queue wasn't certain to come to that unit when this one was sent: if all queues only look at events, and those have the signals that the CPU
 *     has given and that were sent by then. Else a correct program, whose events have another order than its calls, would stand still;
 *   - all units of its queue that updated a fence before it waits for it are over, and the unit before it if it is a further part;
 *   - all events that its queue waits for before it have their values.
 * A signal comes when all before it in its queue is over and the CPU can see what was written. A correct program is one that ends if every queue simply works
 * off its list in order, and only looks at events. Where a random one doesn't, the test's CPU signals the events that are missing there, and then it has to end
 * with our way, too. */
#pragma once
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "commands/commands.h"

/* ---- chance ---- */

static uint64_t chance_state = 1;
static uint32_t any(uint32_t n) { /* 0 to n - 1. Only on the thread of the test */
    chance_state ^= chance_state << 13, chance_state ^= chance_state >> 7, chance_state ^= chance_state << 17;
    return (uint32_t)((chance_state * 0x2545f4914f6cdd1dull >> 32) % n);
}

/* ---- what the kernel below offers ---- */

static uint64_t kernel_chain(uint32_t unit);              /* address of a chain that is this unit */
static void kernel_signal_event(uint32_t event, uint64_t value); /* by the CPU */
static uint64_t kernel_event_value(uint32_t event);
static bool kernel_step(void);                            /* with 'world' not held. False: nothing to do just now */
static const bool kernel_shows_all;                       /* when caches are cleaned, and what it cancels */

/* ---- the program ---- */

enum { QUEUES = 62, BUFFERS = 400, UNITS = 2400, STEPS = 90, ROOM = 200, USES = 5, ROOTS = 14, RESOURCES = 24, FENCES = 4, EVENTS = 4, LISTS = 2, BLOCK = 16384 };
struct use { uint32_t resource, access, offset, blocks; bool residency; };
struct unit {
    uint32_t buffer, step, uses, fences, encoder;
    struct use use[USES];
    struct { uint32_t fence; bool update; } fence[3];
    bool after_last, fails, jobs;
    /* what happened */
    bool began, over, failed, refused;
    uint64_t end_time; /* 0: it did not end well */
};
struct step { enum { DO_UNIT, DO_WAIT, DO_SIGNAL } kind; uint32_t unit, event; uint64_t value; };
struct buffer {
    uint32_t queue, steps, list, place; /* 'place': in its queue */
    struct step step[ROOM]; /* random programs take STEPS at most */
    bool broken, listed, refused;       /* an error while encoding; has a residency set; the kernel didn't take all of it */
    struct g57m_commands *commands;
    uint64_t sent_time, given;
    uint32_t scheduled, ended;
    struct g57m_end end;
};
struct memory { uint64_t cleaned, forgotten; }; /* when, of one block */

static pthread_mutex_t world = PTHREAD_MUTEX_INITIALIZER;
static uint64_t now = 1; /* counts events of the world */
static struct buffer buffers[BUFFERS];
static struct unit units[UNITS];
static uint32_t buffer_count, unit_count, queue_count, done_count;
static uint32_t by_queue[QUEUES][BUFFERS], in_queue[QUEUES], told_scheduled[QUEUES], told_ended[QUEUES];
static bool queue_alone[QUEUES];
static uint64_t cpu_value[EVENTS];
static struct g57m_resource resources[RESOURCES];
static uint32_t block_of[RESOURCES];      /* its first one in 'memory' */
static struct memory memory[RESOURCES * 4 + 8];
static struct g57m_fence *fences[QUEUES][FENCES]; /* one is only good in one queue */
static struct g57m_event *events[EVENTS];
static struct g57m_list *lists[LISTS];
static struct g57m_queue *queues[QUEUES];
static struct g57m_device device;
static uint32_t seed_now;
static uint8_t unsure[UNITS][UNITS]; /* [n][k]: when n was sent it wasn't certain that k ends */
static bool world_gone; /* the kernel answers nothing any more, and nobody counts on what runs */

#define RIGHT(is, ...) ((is) ? (void)0 : (check_failed(__FILE_NAME__, __LINE__, #is, __VA_ARGS__), (void)fprintf(stderr, "  seed %u\n", seed_now)))

/* ---- Metal's rules. All with 'world' ---- */

static bool conflict(const struct unit *a, const struct unit *b) {
    for (uint32_t i = 0; i < a->uses; i++)
        for (uint32_t k = 0; k < b->uses; k++) {
            const struct g57m_resource *const x = &resources[a->use[i].resource], *const y = &resources[b->use[k].resource];
            if (x->root == y->root && x->tracked && y->tracked && !a->use[i].residency && !b->use[k].residency && (a->use[i].access | b->use[k].access) & G57_WRITES) return true;
        }
    return false;
}
static bool fenced(const struct unit *before, const struct unit *u) {
    for (uint32_t i = 0; i < before->fences; i++)
        for (uint32_t k = 0; before->fence[i].update && k < u->fences; k++)
            if (!u->fence[k].update && u->fence[k].fence == before->fence[i].fence) return true;
    return false;
}
static bool must_follow(const struct unit *before, const struct unit *u) {
    const uint32_t p = buffers[before->buffer].queue, q = buffers[u->buffer].queue;
    if (u->after_last && before->buffer == u->buffer && u == before + 1) return true;
    if (p == q && fenced(before, u)) return true;
    return (p == q || (!queue_alone[p] && !queue_alone[q] && !unsure[u - units][before - units])) && conflict(before, u);
}
/* The real scheduler doesn't tell what it has cancelled: then it is enough that an earlier one of the same command buffer has failed */
static bool cancelled(const struct unit *u) {
    const struct buffer *const b = &buffers[u->buffer];
    for (uint32_t i = 0; !kernel_shows_all && !u->began && i < b->steps; i++)
        if (b->step[i].kind == DO_UNIT && units[b->step[i].unit].failed) return true;
    return false;
}
static bool gone_before(const struct unit *u) { return !u->jobs || u->over || buffers[u->buffer].broken || (!u->began && buffers[u->buffer].refused) || cancelled(u); }
/* What stands between unit n and its beginning. ~0: nothing */
static uint32_t open_before(uint32_t n) {
    for (uint32_t i = n; i--;)
        if (!gone_before(&units[i]) && must_follow(&units[i], &units[n])) return i;
    return ~0u;
}
static bool open_wait(uint32_t buffer, uint32_t steps) {
    const struct buffer *const b = &buffers[buffer];
    uint64_t value[EVENTS];
    for (uint32_t i = 0; i < EVENTS; i++) value[i] = kernel_event_value(i);
    for (uint32_t i = 0; i <= b->place; i++) {
        const struct buffer *const e = &buffers[by_queue[b->queue][i]];
        for (uint32_t k = 0; k < (i == b->place ? steps : e->steps); k++)
            if (e->step[k].kind == DO_WAIT && value[e->step[k].event] < e->step[k].value) return true;
    }
    return false;
}
/* 'to' of each cached block that unit u may reach, through a residency set too */
static bool all_blocks(const struct unit *u, bool writes, uint64_t since) {
    const struct buffer *const b = &buffers[u->buffer];
#define LOOK(r, from, count, access) do { \
        if (resources[r].cached && (!writes || (resources[r].writable && (access) & G57_WRITES))) \
            for (uint32_t k_ = 0; k_ < (count); k_++) { \
                const struct memory *const m = &memory[block_of[r] + (from) + k_]; \
                if ((writes ? m->forgotten : m->cleaned) < since) return false; \
            } \
    } while (0)
    for (uint32_t i = 0; i < u->uses; i++) LOOK(u->use[i].resource, u->use[i].offset, u->use[i].blocks, u->use[i].access);
    for (uint32_t i = 0; b->listed && i < lists[b->list]->count; i++) LOOK((uint32_t)(lists[b->list]->resource[i] - resources), 0, lists[b->list]->resource[i]->bytes / BLOCK, 3);
#undef LOOK
    return true;
}
/* What the CPU may look at after this unit has to be out of its caches' way */
static bool visible(const struct unit *u) { return !kernel_shows_all || !u->end_time || all_blocks(u, true, u->end_time); }

static void show_unit(uint32_t n) {
    const struct unit *const u = &units[n];
    fprintf(stderr, "  unit %u: buffer %u, step %u, queue %u%s%s, encoder %u:", n, u->buffer, u->step, buffers[u->buffer].queue, queue_alone[buffers[u->buffer].queue] ? " (alone)" : "", u->after_last ? ", after last" : "", u->encoder);
    for (uint32_t i = 0; i < u->uses; i++) fprintf(stderr, " %u%s%s of root %u%s", u->use[i].resource, u->use[i].access & 1 ? "r" : "", u->use[i].access & 2 ? "w" : "", (uint32_t)(resources[u->use[i].resource].root - resources), !resources[u->use[i].resource].tracked ? " untracked" : u->use[i].residency ? " residency" : "");
    for (uint32_t i = 0; i < u->fences; i++) fprintf(stderr, " %s %u", u->fence[i].update ? "update" : "fence", u->fence[i].fence);
    fputc('\n', stderr);
}
static void unit_begins(uint32_t n) {
    struct unit *const u = &units[n];
    const struct buffer *const b = &buffers[u->buffer];
    now++;
    RIGHT(!u->began, "unit %u runs twice", n);
    RIGHT(!u->refused, "unit %u runs, and the kernel had refused it", n);
    RIGHT(!b->broken, "unit %u of a broken command buffer runs", n);
    u->began = true;
    const uint32_t before = open_before(n);
    RIGHT(before == ~0u, "unit %u (buffer %u, queue %u) begins before %u is over", n, u->buffer, b->queue, before);
    if (before != ~0u) {
        show_unit(before), show_unit(n);
        const struct buffer *const e = &buffers[units[before].buffer];
        fprintf(stderr, "  began %u, over %u; buffer %u, scheduled %u, ended %u:", units[before].began, units[before].over, units[before].buffer, e->scheduled, e->ended);
        for (uint32_t i = 0; i < e->steps; i++) fprintf(stderr, e->step[i].kind == DO_UNIT ? " %u%s%s" : e->step[i].kind == DO_WAIT ? " wait" : " signal", e->step[i].unit, units[e->step[i].unit].fails ? " fails" : "", units[e->step[i].unit].over ? " over" : "");
        fputc('\n', stderr);
    }
    RIGHT(!open_wait(u->buffer, u->step), "unit %u begins before its event", n);
    bool cut = false;
    for (uint32_t i = u->step; i--;) {
        cut |= b->step[i].kind != DO_UNIT;
        RIGHT(!(cut && b->step[i].kind == DO_UNIT && units[b->step[i].unit].failed), "unit %u runs after %u has failed in an earlier part", n, b->step[i].unit);
    }
    if (kernel_shows_all) RIGHT(all_blocks(u, false, b->sent_time), "unit %u: the CPU's caches still have something of it", n);
}
static void unit_ends(uint32_t n, bool good) { units[n].over = true, units[n].failed = !good, units[n].end_time = good ? ++now : 0; }
/* Its submission is over without it */
__attribute__((unused)) static void unit_dropped(uint32_t n) { units[n].over = true; }

/* The kernel raises an event. Somebody must have been allowed to do so */
__attribute__((unused)) static void event_raised(uint32_t e, uint64_t value, uint64_t before) {
    bool good = value <= cpu_value[e] || value <= before;
    for (uint32_t i = 0; !good && i < buffer_count; i++) {
        const struct buffer *const b = &buffers[i];
        for (uint32_t k = 0; !good && k < b->steps; k++) {
            if (b->step[k].kind != DO_SIGNAL || b->step[k].event != e || b->step[k].value != value) continue;
            good = !open_wait(i, k);
            for (uint32_t p = 0; good && p <= b->place; p++) {
                const struct buffer *const f = &buffers[by_queue[b->queue][p]];
                for (uint32_t s = 0; good && s < (p == b->place ? k : f->steps); s++)
                    if (f->step[s].kind == DO_UNIT) good = gone_before(&units[f->step[s].unit]) && visible(&units[f->step[s].unit]);
            }
        }
    }
    RIGHT(good, "event %u gets %llu before all ahead of it is over and visible", e, (unsigned long long)value);
}

/* ---- what commands/ tells ---- */

static void scheduled(struct g57m_commands *c) {
    pthread_mutex_lock(&world);
    struct buffer *const b = c->user;
    RIGHT(b->scheduled++ == 0, "scheduled %u times", b->scheduled);
    RIGHT(!b->ended, "scheduled after the end");
    RIGHT(told_scheduled[b->queue]++ == b->place, "scheduled in another order than sent");
    RIGHT(world_gone || !open_wait((uint32_t)(b - buffers), b->steps), "scheduled before its last event");
    for (uint32_t i = 0; !world_gone && !b->broken && i < b->steps; i++) {
        const uint32_t n = b->step[i].unit;
        if (b->step[i].kind != DO_UNIT || gone_before(&units[n])) continue;
        for (uint32_t k = 0; k < n; k++) /* what other queues still have to do for it */
            if (!gone_before(&units[k]) && buffers[units[k].buffer].queue != b->queue) RIGHT(!must_follow(&units[k], &units[n]), "scheduled, and unit %u still waits for %u of another queue", n, k);
    }
    pthread_mutex_unlock(&world);
}
static void ended(struct g57m_commands *c) {
    pthread_mutex_lock(&world);
    struct buffer *const b = c->user;
    b->end = c->end;
    RIGHT(b->ended++ == 0, "ended %u times", b->ended);
    RIGHT(b->scheduled == 1, "ended without being scheduled");
    RIGHT(told_ended[b->queue]++ == b->place, "ended in another order than sent");
    if (world_gone) {
        for (uint32_t i = 0; i < b->steps; i++) {
            const struct step *const s = &b->step[i];
            if (s->kind == DO_UNIT) RIGHT(gone_before(&units[s->unit]) || b->end.result || b->end.error, "unit %u never ran, and the end says %u", s->unit, b->end.result);
            else if (s->kind == DO_SIGNAL) RIGHT(b->end.raise || kernel_event_value(s->event) >= s->value, "nobody is told to signal event %u", s->event);
        }
        goto over;
    }
    bool failed = b->broken || b->refused, named = b->refused;
    for (uint32_t i = 0; i < b->steps; i++) {
        if (b->step[i].kind != DO_UNIT || b->broken) continue;
        const struct unit *const u = &units[b->step[i].unit];
        RIGHT(gone_before(u), "the end comes before unit %u's", b->step[i].unit);
        RIGHT(visible(u), "the end comes before unit %u's writes can be seen", b->step[i].unit);
        if (u->failed) failed = true, named |= u->encoder == b->end.encoder;
    }
    RIGHT(failed == (b->end.result || b->end.error), "the end says %u, %u", b->end.result, b->end.error);
    for (uint32_t i = 0; !failed && i < b->steps; i++)
        if (b->step[i].kind == DO_UNIT && units[b->step[i].unit].jobs) RIGHT(units[b->step[i].unit].end_time, "unit %u never ran", b->step[i].unit);
    if (failed && !b->broken) RIGHT(named, "encoder %u is said to have failed", b->end.encoder);
over:
    pthread_mutex_unlock(&world);
    g57m_commands_empty(c);
    pthread_mutex_lock(&world);
    done_count++;
    pthread_mutex_unlock(&world);
}
static const struct g57m_queue_calls queue_calls = {scheduled, ended};

/* ---- making one ---- */

static void object_gone(struct g57m_object *o) { check_failed(__FILE_NAME__, __LINE__, "references", "one too many is given back"); }
static void make_resources(void (*memory_of)(uint32_t n, struct g57m_resource *r)) {
    uint32_t block = 0;
    for (uint32_t i = 0; i < RESOURCES; i++) {
        struct g57m_resource *const r = &resources[i];
        const bool view = i >= ROOTS;
        struct g57m_resource *const root = view ? &resources[(i * 5) % ROOTS] : r;
        memset(r, 0, sizeof(*r));
        g57m_object_init(&r->object, object_gone);
        r->device = &device, r->root = root;
        if (view) {
            r->handle = root->handle, r->cached = root->cached, r->writable = root->writable, r->surface = root->surface, r->tracked = i % 7 != 0;
            r->gpu = root->gpu + BLOCK * (i % 2), r->offset = root->offset + BLOCK * (i % 2), r->bytes = root->bytes - BLOCK * (i % 2), block_of[i] = block_of[root - resources] + i % 2;
        } else {
            r->cached = i % 3 != 0, r->writable = i != 4, r->tracked = i % 5 != 4, r->surface = i == 5 || i == 7 ? i : 0, r->bytes = 4 * BLOCK;
            memory_of(i, r);
            block_of[i] = block, block += 4;
        }
    }
    for (uint32_t i = 0; i < LISTS; i++) {
        lists[i] = calloc(1, sizeof(*lists[i]) + 4 * sizeof(struct g57m_resource *));
        g57m_object_init(&lists[i]->object, object_gone);
        lists[i]->count = 4;
        for (uint32_t k = 0; k < 4; k++) lists[i]->resource[k] = &resources[i * 4 + k + 1];
    }
}

/* Every queue works off its list. Where all stand still, the CPU has to help: cpu_value */
static void simulate(void) {
    uint32_t at[QUEUES] = {0}, step[QUEUES] = {0};
    static bool passed[UNITS];
    memset(passed, 0, sizeof(passed));
    uint64_t value[EVENTS] = {0};
    for (;;) {
        bool moved = false, left = false;
        for (uint32_t q = 0; q < queue_count; q++) {
            while (at[q] < in_queue[q]) {
                const struct buffer *const b = &buffers[by_queue[q][at[q]]];
                if (step[q] == b->steps) { at[q]++, step[q] = 0, moved = true; continue; }
                const struct step *const s = &b->step[step[q]];
                if (s->kind == DO_WAIT && value[s->event] < s->value) break;
                if (s->kind == DO_SIGNAL && value[s->event] < s->value) value[s->event] = s->value;
                if (s->kind == DO_UNIT && !b->broken && units[s->unit].jobs) {
                    bool free = true;
                    for (uint32_t i = 0; free && i < s->unit; i++) free = passed[i] || buffers[units[i].buffer].queue != q || buffers[units[i].buffer].broken || !units[i].jobs || !must_follow(&units[i], &units[s->unit]);
                    if (!free) break;
                }
                if (s->kind == DO_UNIT) passed[s->unit] = true;
                step[q]++, moved = true;
            }
            left |= at[q] < in_queue[q];
        }
        if (!left) break;
        for (uint32_t q = 0; !moved && q < queue_count; q++) {
            if (at[q] == in_queue[q]) continue;
            const struct step *const s = &buffers[by_queue[q][at[q]]].step[step[q]];
            if (s->kind == DO_WAIT) value[s->event] = cpu_value[s->event] = s->value, moved = true;
        }
        if (!moved) abort(); /* can't be: hazards only look back */
    }
}

/* Before buffer n is sent: what of the earlier ones is certain to end, for each of its units. Its own signals count for those behind them */
static void look_ahead(uint32_t n) {
    const struct buffer *const b = &buffers[n];
    static bool comes[UNITS];
    for (uint32_t k = 0; k < b->steps; k++) {
        if (!k || b->step[k - 1].kind == DO_SIGNAL) {
            uint32_t at[QUEUES] = {0}, step[QUEUES] = {0};
            uint64_t value[EVENTS];
            for (uint32_t e = 0; e < EVENTS; e++) value[e] = kernel_event_value(e);
            memset(comes, 0, sizeof(comes));
            for (bool moved = true; moved;) {
                moved = false;
                for (uint32_t q = 0; q < queue_count; q++)
                    while (at[q] < in_queue[q] && by_queue[q][at[q]] <= n) {
                        const struct buffer *const e = &buffers[by_queue[q][at[q]]];
                        if (step[q] == (e == b ? k : e->steps)) {
                            if (e == b) break;
                            at[q]++, step[q] = 0, moved = true;
                            continue;
                        }
                        const struct step *const s = &e->step[step[q]];
                        if (s->kind == DO_WAIT && value[s->event] < s->value) break;
                        if (s->kind == DO_SIGNAL && value[s->event] < s->value) value[s->event] = s->value;
                        if (s->kind == DO_UNIT) comes[s->unit] = true;
                        step[q]++, moved = true;
                    }
            }
        }
        if (b->step[k].kind == DO_UNIT)
            for (uint32_t i = 0; i < b->step[k].unit; i++) unsure[b->step[k].unit][i] = !comes[i];
    }
}

static void new_program(uint32_t over) {
    for (uint32_t i = 0; i < unit_count; i++) memset(unsure[i], 0, unit_count);
    memset(units, 0, sizeof(*units) * unit_count), memset(in_queue, 0, sizeof(in_queue)), memset(told_scheduled, 0, sizeof(told_scheduled)), memset(told_ended, 0, sizeof(told_ended));
    memset(cpu_value, 0, sizeof(cpu_value)), memset(queue_alone, 0, sizeof(queue_alone));
    unit_count = buffer_count = done_count = 0;
    queue_count = over;
}
static struct buffer *new_buffer(uint32_t queue) {
    struct buffer *const b = &buffers[buffer_count];
    memset(b, 0, sizeof(*b));
    b->queue = queue, b->place = in_queue[queue], by_queue[queue][in_queue[queue]++] = buffer_count++;
    return b;
}
static void random_program(uint32_t count, uint32_t over) {
    new_program(over);
    for (uint32_t i = 0; i < over; i++) queue_alone[i] = !any(8);
    uint64_t next_value[EVENTS] = {0};
    const uint32_t few = any(25) ? 1 + any(4) * any(4) : STEPS, troubles = !any(4) && !getenv("CALM"), eventful = any(4);
    for (uint32_t i = 0; i < count; i++) {
        struct buffer *const b = new_buffer(any(queue_count));
        b->broken = troubles && !any(40), b->listed = !any(4), b->list = any(LISTS);
        b->steps = any(6) ? any(few > STEPS ? STEPS : few) + 1 : any(10);
        if (b->steps > STEPS) b->steps = STEPS;
        for (uint32_t k = 0; k < b->steps; k++) {
            struct step *const s = &b->step[k];
            const uint32_t kind = eventful ? any(4 * eventful) : 9;
            if (kind < 2 || unit_count == UNITS) { /* waits mostly for what comes, sometimes for what nobody signals */
                s->event = any(EVENTS);
                if (kind == 1) s->kind = DO_SIGNAL, s->value = ++next_value[s->event];
                else s->kind = DO_WAIT, s->value = next_value[s->event] + (any(2) ? any(3) : 0);
                continue;
            }
            s->kind = DO_UNIT, s->unit = unit_count;
            struct unit *const u = &units[unit_count++];
            u->buffer = i, u->step = k, u->encoder = k + 10, u->jobs = any(30) != 0;
            u->fails = troubles && !any(30);
            u->after_last = k && b->step[k - 1].kind == DO_UNIT && units[b->step[k - 1].unit].jobs && !any(6);
            u->uses = any(USES + 1);
            for (uint32_t n = 0; n < u->uses; n++) {
                struct use *const e = &u->use[n];
                e->resource = any(RESOURCES), e->access = 1 + any(3), e->residency = !any(8);
                const uint32_t blocks = (uint32_t)(resources[e->resource].bytes / BLOCK);
                e->offset = any(blocks), e->blocks = 1 + any(blocks - e->offset);
                if (!resources[e->resource].writable) e->access = G57_READS;
            }
            u->fences = any(3) ? 0 : 1 + any(3);
            for (uint32_t n = 0; n < u->fences; n++) u->fence[n].fence = any(FENCES), u->fence[n].update = any(2);
            if (!u->jobs) u->uses = 0, u->after_last = false, u->fails = false;
        }
    }
    simulate();
}

/* ---- running it ---- */

static void encode(uint32_t n) {
    struct buffer *const b = &buffers[n];
    struct g57m_commands *const c = b->commands = g57m_commands_make(queues[b->queue], any(4) != 0);
    c->user = b;
    const uint32_t breaks = b->broken ? any(b->steps + 1) : ~0u;
    for (uint32_t k = 0; k <= b->steps; k++) {
        if (k == breaks) g57m_commands_fail(c, G57M_INVALID, "on purpose");
        if (k == b->steps) break;
        const struct step *const s = &b->step[k];
        if (s->kind != DO_UNIT) {
            g57m_add_event(c, events[s->event], s->value, s->kind == DO_SIGNAL);
            continue;
        }
        const struct unit *const u = &units[s->unit];
        struct g57m_use use[USES];
        struct g57m_fence_use fence[3];
        for (uint32_t i = 0; i < u->uses; i++) {
            const struct use *const e = &u->use[i];
            use[i] = (struct g57m_use){&resources[e->resource], e->access, e->residency, (uint64_t)e->offset * BLOCK, (uint64_t)e->blocks * BLOCK};
            if (e->offset + e->blocks == resources[e->resource].bytes / BLOCK && any(2)) use[i].bytes = 0; /* to the end */
            g57m_commands_bind(c, &resources[e->resource]);
        }
        for (uint32_t i = 0; i < u->fences; i++) fence[i] = (struct g57m_fence_use){fences[b->queue][u->fence[i].fence], u->fence[i].update};
        struct g57m_unit x = {.use = use, .fence = fence, .uses = u->uses, .fences = u->fences, .encoder = u->encoder, .after_last = u->after_last};
        if (u->jobs) x.item.kind = G57_COMPUTE, x.item.first = kernel_chain(s->unit);
        g57m_add_unit(c, &x);
    }
    if (b->listed) g57m_add_residency(c, lists[b->list]);
    struct g57m_piece piece;
    if (!any(20) && g57m_take(&device, G57M_TABLES, 64, 64, &piece)) g57m_commands_give(c, &piece);
    uint32_t got;
    if (!any(20)) g57m_blocks_more(g57m_commands_blocks(c, G57M_JOBS), 256, &got);
}
/* All over, in so many microseconds without any progress at most */
static bool finish(uint64_t patience) {
    uint64_t since = g57m_now_us();
    for (uint32_t before = 0;;) {
        const bool some = kernel_step();
        pthread_mutex_lock(&world);
        const uint32_t done = done_count;
        pthread_mutex_unlock(&world);
        if (done == buffer_count) return true;
        if (some || done != before) before = done, since = g57m_now_us();
        else if (g57m_now_us() - since > patience) return false;
        else usleep(10);
    }
}
static void look_at_serials(void) {
    const uint64_t e = g57m_ended(&device);
    pthread_mutex_lock(&world);
    for (uint32_t i = 0; i < buffer_count; i++) {
        if (!buffers[i].given || buffers[i].given > e) continue;
        for (uint32_t k = 0; k < buffers[i].steps; k++)
            if (buffers[i].step[k].kind == DO_UNIT) RIGHT(gone_before(&units[buffers[i].step[k].unit]), "all up to %llu is said to be over, and unit %u isn't", (unsigned long long)e, buffers[i].step[k].unit);
    }
    pthread_mutex_unlock(&world);
    RIGHT(e <= g57m_given(&device), "ended %llu of %llu", (unsigned long long)e, (unsigned long long)g57m_given(&device));
}
static void show_stuck(void) {
    pthread_mutex_lock(&world);
    for (uint32_t i = 0, n = 0; i < buffer_count && n < 12; i++) {
        const struct buffer *const b = &buffers[i];
        if (b->ended) continue;
        fprintf(stderr, "  buffer %u, queue %u, scheduled %u:", i, b->queue, b->scheduled), n++;
        for (uint32_t k = 0; k < b->steps; k++) {
            const struct step *const s = &b->step[k];
            if (s->kind == DO_UNIT) fprintf(stderr, " unit %u%s", s->unit, units[s->unit].over ? " over" : units[s->unit].began ? " runs" : "");
            else fprintf(stderr, " %s %u >= %llu (%llu)", s->kind == DO_WAIT ? "wait" : "signal", s->event, (unsigned long long)s->value, (unsigned long long)kernel_event_value(s->event));
        }
        fputc('\n', stderr);
    }
    pthread_mutex_unlock(&world);
}
/* 'events' are new ones. False: it stands still */
static bool run_program(void) {
    const uint32_t count = buffer_count;
    for (uint32_t i = 0; i < queue_count * FENCES; i++) fences[i / FENCES][i % FENCES] = g57m_fence_make();
    for (uint32_t i = 0; i < queue_count; i++) queues[i] = g57m_queue_make(&device, &queue_calls, NULL, queue_alone[i]);
    const uint32_t steps = any(3) ? any(6) : 0;
    for (uint32_t i = 0; i < count; i++) encode(i);
    for (uint32_t i = 0; i < count;) { /* several at once as long as they are of one queue */
        struct g57m_commands *some[8];
        uint32_t n = 0;
        pthread_mutex_lock(&world);
        for (; i + n < count && n < 8 && buffers[i + n].queue == buffers[i].queue; n++) some[n] = buffers[i + n].commands, buffers[i + n].sent_time = ++now, look_ahead(i + n);
        pthread_mutex_unlock(&world);
        g57m_submit(queues[buffers[i].queue], some, n);
        pthread_mutex_lock(&world);
        for (uint32_t k = 0; k < n; k++) buffers[i + k].given = g57m_given(&device);
        pthread_mutex_unlock(&world);
        for (uint32_t k = 0; k < n; k++) g57m_drop(some[k]);
        i += n;
        for (uint32_t k = any(steps + 1); k; k--) kernel_step();
        if (!any(4)) look_at_serials();
    }
    for (uint32_t i = 0; i < EVENTS; i++)
        if (cpu_value[i]) kernel_signal_event(i, cpu_value[i]);
    const bool good = finish(5000000);
    RIGHT(good, "%u of %u command buffers never end", buffer_count - done_count, buffer_count);
    if (!good) return show_stuck(), false;
    look_at_serials();
    RIGHT(g57m_ended(&device) == g57m_given(&device), "all is over, and %llu of %llu have ended", (unsigned long long)g57m_ended(&device), (unsigned long long)g57m_given(&device));
    for (uint32_t i = 0; i < queue_count; i++) g57m_drop(queues[i]);
    /* The waiting threads may be at the last one's end still. But they don't keep it: there are only 64 places */
    uint32_t there = 1;
    for (const uint64_t until = g57m_now_us() + 3000000; there && g57m_now_us() < until; usleep(there ? 10 : 0)) {
        pthread_mutex_lock(&device.order->lock);
        there = 0;
        for (uint32_t i = 0; i < G57M_QUEUES; i++) there += device.order->queue[i] != NULL;
        pthread_mutex_unlock(&device.order->lock);
    }
    RIGHT(!there, "%u queues stay", there);
    for (uint32_t i = 0; i < queue_count * FENCES; i++) g57m_drop(fences[i / FENCES][i % FENCES]);
    for (uint32_t i = 0; i < RESOURCES; i++) RIGHT(atomic_load(&resources[i].object.references) == 1, "resource %u has %u references", i, atomic_load(&resources[i].object.references));
    return atomic_load(&checks_failed) == 0;
}
