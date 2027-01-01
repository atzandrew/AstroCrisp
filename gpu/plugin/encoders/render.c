/* SPDX-License-Identifier: MIT */
#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "g57_claims.h"
#include "mali_bindings.h"
#include "util/macros.h"

static const char NO_MEMORY[] = "no memory to encode";
static bool no_memory(struct g57e_render *r) { return g57e_fail(&r->e, G57M_NO_MEMORY, NO_MEMORY), false; }
static bool invalid(struct g57e_render *r, const char *why) { return g57e_fail(&r->e, G57M_INVALID, why), false; }

/* Room for one more */
static bool grow(void *list, uint32_t count, uint32_t *room, size_t size) {
    if (count < *room) return true;
    const uint32_t more = *room ? 2 * *room : 8;
    void *const now = realloc(*(void **)list, more * size);
    if (!now) return false;
    return *(void **)list = now, *room = more, true;
}

/* ---- targets ---- */

static struct mali_target *target(struct mali_pass *p, unsigned i) { return i == G57E_DEPTH ? &p->depth : i == G57E_STENCIL ? &p->stencil : &p->target[i]; }

static bool cut(struct g57e_encoder *e);
void g57e_render_begin(struct g57e_render *r, struct g57m_commands *c, uint32_t number) {
    memset(r, 0, sizeof(*r));
    g57e_begin(&r->e, c, number, false);
    r->e.next = cut;
    r->pass.width = r->pass.height = UINT32_MAX;
    for (unsigned i = 0; i < 2; i++) g57e_bound_init(&r->bound[i]);
    r->draw.vertex_words = r->bound[G57E_VERTEX].words, r->draw.fragment_words = r->bound[G57E_FRAGMENT].words, r->draw.vertex_size = r->bound[G57E_VERTEX].size;
    r->draw.tables = g57m_tables(r->e.device);
}

/* One level and layer of a texture, or of its plane for the stencil. NULL: good */
static const char *find(const struct g57m_texture *t, unsigned i, struct g57e_place p, struct mali_texture *to, uint64_t *pixels, uint32_t *level, uint32_t *layer) {
    const struct mali_format_info *const f = mali_format_of(t->metal);
    const bool plane = i == G57E_STENCIL && t->stencil.format, volume = t->layout.dimension == MALI_TEXTURE_DIMENSION_3D;
    if (!f || t->view.texels) return "a target that nothing can be drawn to";
    const bool stencil = plane || t->layout.format == PIPE_FORMAT_S8_UINT;
    if (i == G57E_STENCIL ? !stencil : !(f->can & MALI_CAN_TARGET) || f->depth != (i == G57E_DEPTH) || (i != G57E_DEPTH && stencil)) return "a target with a format for something else";
    if (p.level >= t->view.levels) return "a target with a level that the texture doesn't have";
    *level = t->view.first_level + (uint32_t)p.level;
    if (volume ? p.slice || p.plane >= u_minify(t->layout.depth, *level) : p.plane || p.slice >= t->view.layers) return "a target with a slice that the texture doesn't have";
    *layer = volume ? (uint32_t)p.plane : t->view.first_layer + (uint32_t)p.slice;
    *to = plane ? t->stencil : t->layout;
    if (!plane) to->format = t->view.format;
    *pixels = plane ? t->stencil_pixels : t->pixels;
    return NULL;
}
static void name(struct g57e_render *r, struct g57m_texture *t, uint32_t access) {
    if (!g57m_commands_bind(r->e.commands, t)) r->e.failed = true;
    g57e_use(&r->e, &t->resource, access, 0, 0, false);
}
void g57e_render_target(struct g57e_render *r, unsigned i, struct g57m_texture *t, struct g57e_place p, uint64_t load, const double color[4], uint32_t stencil) {
    struct mali_pass *const pass = &r->pass;
    struct mali_target *const to = target(pass, i);
    if (!t || r->e.failed) return;
    const char *const wrong = find(t, i, p, &to->texture, &to->pixels, &to->level, &to->layer);
    if (wrong) { invalid(r, wrong); return; }
    if (pass->samples && pass->samples != to->texture.samples) { invalid(r, "targets with different numbers of samples"); return; }
    pass->samples = to->texture.samples;
    pass->width = MIN2(pass->width, u_minify(to->texture.width, to->level)), pass->height = MIN2(pass->height, u_minify(to->texture.height, to->level));
    r->there |= 1u << i;
    if (i < G57E_DEPTH) pass->targets = MAX2(pass->targets, i + 1);
    to->clear = load == G57E_CLEAR, to->load = load == G57E_LOAD && !t->memoryless, to->store = !t->memoryless;
    if (i < G57E_DEPTH) g57e_clear_color(to->color, to->texture.format, color);
    else if (i == G57E_DEPTH) to->color[0] = (float)CLAMP(color[0], 0, 1);
    else to->stencil = (uint8_t)stencil;
    if (t->memoryless) r->memoryless |= 1u << i, to->pixels = 1;
    else name(r, t, G57_READS | G57_WRITES);
}
void g57e_render_resolve(struct g57e_render *r, unsigned i, struct g57m_texture *t, struct g57e_place p, enum mali_resolve how) {
    struct mali_target *const to = target(&r->pass, i);
    if (!t || !(r->there >> i & 1) || r->e.failed) return;
    const char *const wrong = find(t, i, p, &to->resolve_texture, &r->resolve[i], &to->resolve_level, &to->resolve_layer);
    if (wrong) { invalid(r, wrong); return; }
    if (t->memoryless || to->resolve_texture.samples > 1 || to->resolve_texture.format != to->texture.format || u_minify(t->layout.width, to->resolve_level) < r->pass.width ||
        u_minify(t->layout.height, to->resolve_level) < r->pass.height) {
        invalid(r, "samples can't be resolved into this texture");
        return;
    }
    to->resolve = how;
    name(r, t, G57_WRITES);
}
void g57e_render_store(struct g57e_render *r, unsigned i, uint64_t store) {
    struct mali_target *const to = target(&r->pass, i);
    if (!(r->there >> i & 1)) return;
    to->store = store != G57E_DONT_STORE && store != G57E_RESOLVE && !(r->memoryless >> i & 1); /* one that is never told is stored */
    to->resolved = store == G57E_RESOLVE || store == G57E_STORE_AND_RESOLVE ? r->resolve[i] : 0;
}
void g57e_render_samples(struct g57e_render *r, uint64_t without, const float (*at)[2], uint64_t samples) {
    if (r->e.failed) return;
    if (!r->there) r->pass.samples = (uint32_t)MIN2(MAX2(without, 1), 255);
    if (!samples) return;
    if (samples != r->pass.samples) { invalid(r, "positions for another number of samples"); return; }
    float usual[4][2] = {{0}}; /* the chip has no others */
    bool same = g57_sample_positions((unsigned)samples, usual);
    for (uint64_t i = 0; same && i < samples; i++) same = fabsf(at[i][0] - usual[i][0]) < 1 / 32.f && fabsf(at[i][1] - usual[i][1]) < 1 / 32.f;
    if (!same) g57e_fail(&r->e, G57M_UNSUPPORTED, "own places for the samples");
}
void g57e_render_start(struct g57e_render *r, uint64_t width, uint64_t height) {
    enum { MOST = 16384 };
    struct mali_pass *const p = &r->pass;
    if (r->e.failed) return;
    if (width) p->width = (uint32_t)MIN2(width, p->width);
    if (height) p->height = (uint32_t)MIN2(height, p->height);
    if (p->width > MOST || p->height > MOST) invalid(r, r->there ? "a pass that is too large" : "a pass without targets and without a size");
    else if (p->samples != 1 && p->samples != 4) g57e_fail(&r->e, G57M_UNSUPPORTED, "only 1 or 4 samples in a pixel");
    r->draw.viewport[2] = p->width, r->draw.viewport[3] = p->height, r->draw.viewport[5] = 1;
    r->draw.scissor[2] = p->width, r->draw.scissor[3] = p->height;
    r->started = g57e_good(&r->e) && g57e_pass(&r->e, p);
}

/* ---- parts ---- */

/* What only lives in the tiles has to lie somewhere until the next part goes on with it */
static bool real_memory(struct g57e_render *r) {
    for (uint32_t left = r->memoryless; left; left &= left - 1) {
        struct mali_target *const t = target(&r->pass, (unsigned)__builtin_ctz(left));
        struct mali_place place[16];
        struct g57m_piece piece;
        /* one level and layer will do */
        t->texture.width = u_minify(t->texture.width, t->level), t->texture.height = u_minify(t->texture.height, t->level);
        t->texture.depth = t->texture.layers = t->texture.levels = 1, t->level = t->layer = 0, t->texture.dimension = MALI_TEXTURE_DIMENSION_2D;
        const uint64_t bytes = mali_texture_layout(&t->texture, place);
        if (!bytes || !g57m_take(r->e.device, G57M_LOCAL, bytes, 4096, &piece)) return no_memory(r);
        g57m_commands_give(r->e.commands, &piece);
        t->pixels = piece.gpu;
    }
    return r->memoryless = 0, true;
}
static const struct g57m_builtin COPY = {"copy", mali_helper_copy, 0}, SUM = {"add up samples", mali_helper_sum, 0}, FILL = {"draw", mali_helper_draw, 0},
                                 EDGES = {"edges", mali_helper_edges, sizeof(uint32_t)};
/* A kernel of our own over 'n' threads, in a unit of compute */
static bool run(struct g57e_render *r, const struct g57m_builtin *b, const void *list, uint32_t bytes, uint32_t n) {
    const struct g57m_compute_pipeline *const p = g57m_builtin(r->e.device, b, NULL);
    const struct mali_ptr at = mali_take(r->e.recorder.chain.descriptors, bytes, 16);
    uint32_t words[MALI_WORDS + 1] = {0};
    if (!p || !at.gpu) return no_memory(r);
    memcpy(at.cpu, list, bytes), memcpy(&words[MALI_WORD_BUFFER], &at.gpu, 8);
    return g57e_dispatch(&r->e, p, &(struct mali_compute){.words = words, .groups = {n, 1, 1}, .group = {1, 1, 1}});
}
/* All draws up to now become a unit, and the pass goes on in the next one. Called with the first member of a g57e_render */
static bool cut(struct g57e_encoder *e) {
    struct g57e_render *const r = (struct g57e_render *)e;
    struct mali_work w;
    if (!real_memory(r)) return false;
    if (!mali_pass_cut(&e->recorder.chain, &r->pass, &w)) return no_memory(r);
    if (!g57e_give(e, &w, true, false)) return false;
    if (!r->team) return mali_pass_begin(&e->recorder.chain, &r->pass) || no_memory(r);
    /* the draws of the other encoders are there already and know where the tiler's start is */
    e->pass = NULL;
    const bool good = run(r, &COPY, &(struct mali_copy){r->begun.gpu, r->pass.begun.gpu}, sizeof(struct mali_copy), MALI_TILER_BYTES / 16) && g57e_next(e);
    return e->pass = &r->pass, r->pass.drawn = false, good;
}

/* ---- state ---- */

void g57e_render_pipeline(struct g57e_render *r, const struct g57m_render_pipeline *p) {
    if (!p || p == r->pipeline || r->e.failed) return;
    if (!g57m_commands_bind(r->e.commands, (void *)p)) { r->e.failed = true; return; }
    const struct mali_pipeline *now = &p->pipeline;
    uint32_t made = 0;
    for (unsigned i = 0; i < 8; i++) {
        made |= (now->format[i] != 0) << i;
        if (p->rasterizes && now->format[i] && r->there >> i & 1 && now->format[i] != r->pass.target[i].texture.format) {
            invalid(r, "a pipeline for targets with other formats");
            return;
        }
    }
    if (p->rasterizes && p->samples != r->pass.samples) { invalid(r, "a pipeline for another number of samples"); return; }
    if (p->rasterizes && made != (r->there & 255)) {
        r->fitted = *now, now = &r->fitted;
        if (!mali_pipeline_fit(&r->fitted, r->there & 255, r->e.recorder.chain.descriptors)) { no_memory(r); return; }
    }
    for (unsigned i = 0; i < 2; i++) {
        struct g57m_slots s = p->slots[i];
        if (i == G57E_VERTEX) s.buffer_read |= p->vertex_buffers;
        g57e_bound_function(&r->bound[i], r->pipeline ? &r->slots[i] : NULL, &s);
        r->slots[i] = s;
        for (uint32_t left = p->inline_samplers[i]; left; left &= left - 1) {
            const unsigned k = (unsigned)__builtin_ctz(left);
            r->bound[i].words[MALI_WORD_SAMPLER + 16 + k] = p->sampler[i][k];
        }
    }
    r->pipeline = p, r->draw.pipeline = now, r->draw.discard = !p->rasterizes;
}
void g57e_render_scissor(struct g57e_render *r, const uint64_t s[4]) {
    for (unsigned i = 0; i < 4; i++) r->draw.scissor[i] = (uint32_t)MIN2(s[i], 1 << 20); /* beyond every target */
}
void g57e_render_visibility(struct g57e_render *r, uint64_t mode, uint64_t offset) {
    struct g57e_encoder *const e = &r->e;
    const struct mali_gpu *const gpu = e->recorder.chain.gpu;
    if (e->failed) return;
    r->draw.counts = MALI_COUNT_NOTHING;
    if (!mode || !r->visibility) return;
    if (mode > MALI_COUNT_SAMPLES || offset % 8 || offset >= r->visibility->bytes || r->visibility->bytes - offset < 8) { invalid(r, "samples are counted outside of the buffer for it"); return; }
    /* this memory belongs to this command buffer alone, which runs once. So it can be zeroed here and now */
    const uint32_t bytes = 8 * gpu->core_range;
    const struct mali_ptr at = mali_take(e->recorder.chain.pool, bytes, 64);
    if (!at.gpu || !grow(&r->sums.sum, r->sums.count, &r->sums.room, sizeof(struct mali_sum))) { no_memory(r); return; }
    memset(at.cpu, 0, bytes);
    r->sums.sum[r->sums.count++] = (struct mali_sum){.from = at.gpu, .to = r->visibility->gpu + offset, .cores = gpu->core_range, .add = r->adds};
    r->draw.counts = (enum mali_count)mode, r->draw.counter = at.gpu;
    g57e_use(e, r->visibility, G57_WRITES | (r->adds ? G57_READS : 0), offset, 8, false);
}

/* ---- draws ---- */

static bool helpers(struct g57e_render *r, uint32_t *stack) {
    struct mali_draw *const d = &r->draw;
    const bool drawn = d->index && d->pipeline->vertex.function->info.writes_global; /* it has to know which vertices the draw has */
    if ((d->lines || drawn) && !r->edges[0]) {
        for (uint32_t i = MALI_EDGES; i--;) {
            const struct g57m_compute_pipeline *const p = g57m_builtin(r->e.device, &EDGES, &i);
            if (!p) return no_memory(r);
            r->edges[i] = &p->program, r->edges_stack = MAX2(r->edges_stack, p->stack);
        }
    }
    if (d->indirect && !r->helper) {
        const struct g57m_compute_pipeline *const p = g57m_builtin(r->e.device, &FILL, NULL);
        if (!p) return no_memory(r);
        r->helper = &p->program, r->helper_stack = p->stack;
    }
    d->helper = r->helper, d->edges = r->edges;
    *stack = MAX3(*stack, d->lines || drawn ? r->edges_stack : 0, d->indirect ? r->helper_stack : 0);
    return true;
}
static bool indices(struct g57e_render *r, const struct g57e_vertices *v, uint64_t *there) {
    struct mali_draw *const d = &r->draw;
    const uint32_t size = v->index_type ? 4 : 2;
    if (v->index_type > 1 || v->index_offset % size) return invalid(r, "indices that are neither 16 nor 32 bits wide, or begin between two");
    if (!v->index || v->index_offset >= v->index->bytes) return false; /* none: nothing is drawn */
    *there = (v->index->bytes - v->index_offset) / size;
    d->index = v->index_type ? MALI_INDEX_32 : MALI_INDEX_16, d->indices = v->index->gpu + v->index_offset, d->most = (uint32_t)MIN2(*there, UINT32_MAX);
    if (!g57m_commands_bind(r->e.commands, v->index)) return r->e.failed = true, false;
    g57e_use(&r->e, v->index, G57_READS, v->index_offset, v->indirect ? 0 : MIN2(v->count, *there) * size, false);
    return true;
}
void g57e_render_draw(struct g57e_render *r, const struct g57e_vertices *v) {
    struct g57e_encoder *const e = &r->e;
    struct mali_draw *const d = &r->draw;
    uint64_t there = UINT64_MAX;
    if (e->failed || !r->started) return;
    if (!r->pipeline) { invalid(r, "a draw without a pipeline"); return; }
    if (!g57e_primitive(v->mode, &d->mode)) { invalid(r, "a draw of something that Metal doesn't have"); return; }
    d->index = MALI_NO_INDEX, d->indirect = 0, d->count = d->first = d->instances = d->first_instance = 0;
    if (!v->indirect && (!v->count || !v->instances)) return;
    if (v->indexed && !indices(r, v, &there)) return;
    if (v->indirect) {
        const uint32_t size = v->indexed ? 20 : 16;
        if (v->indirect_offset % 4 || v->indirect_offset >= v->indirect->bytes || v->indirect->bytes - v->indirect_offset < size) { invalid(r, "an indirect draw without its numbers"); return; }
        if (!g57m_commands_bind(e->commands, v->indirect)) { e->failed = true; return; }
        g57e_use(e, v->indirect, G57_READS, v->indirect_offset, size, false);
        d->indirect = v->indirect->gpu + v->indirect_offset;
    } else {
        if (v->count > UINT32_MAX || v->instances > UINT32_MAX || v->first_instance > UINT32_MAX || (!v->indexed && v->first > UINT32_MAX)) { invalid(r, "a draw with more than 32 bits can say"); return; }
        d->count = (uint32_t)MIN2(v->count, there), d->first = (uint32_t)v->first, d->instances = (uint32_t)v->instances, d->first_instance = (uint32_t)v->first_instance;
    }
    if (r->split && (e->recorder.chain.first || r->pass.drawn) && !e->next(e)) return;
    r->split = false;
    for (unsigned i = 0; i < 2; i++) g57e_bound_use(e, &r->bound[i], &r->slots[i]);
    uint32_t stack = r->pipeline->stack;
    if (!helpers(r, &stack) || !g57e_stack(e, stack)) return;
    while (!mali_record_draw(&e->recorder, &r->pass, d)) {
        if (!e->recorder.full) { no_memory(r); return; }
        if (!g57e_next(e)) return;
    }
}
void g57e_render_barrier(struct g57e_render *r, bool pixels) {
    if (r->e.failed || !r->started) return;
    if (pixels) r->split = true;
    else g57e_barrier(&r->e);
}

/* ---- several encoders ---- */

enum { NUMBERS = 1024 }; /* only jobs that somebody waits for have one: few encoders need any */

static void team_gone(struct g57m_object *o) {
    struct g57e_team *const t = (struct g57e_team *)o;
    for (uint32_t i = 0; i < t->members; i++) {
        struct g57e_member *const m = t->member[i];
        free(m->piece), free(m->uses.use), free(m->uses.place), free(m->fence), free(m->sums.sum), free(m);
    }
    pthread_mutex_destroy(&t->lock);
    free(t->member), free(t);
}
/* An encoder on a thread of its own needs pools of its own */
struct pools { struct g57m_object object; struct g57m_blocks jobs, tables, local; };
static void pools_gone(struct g57m_object *o) {
    struct pools *const p = (struct pools *)o;
    g57m_blocks_give_now(&p->jobs), g57m_blocks_give_now(&p->tables), g57m_blocks_give_now(&p->local); /* the command buffer has ended */
    free(p);
}
static bool own_pools(struct g57e_render *r) {
    struct pools *const p = calloc(1, sizeof(*p));
    struct g57m_device *const d = r->e.device;
    if (!p) return false;
    g57m_object_init(&p->object, pools_gone);
    g57m_blocks_open(&p->jobs, d, G57M_JOBS), g57m_blocks_open(&p->tables, d, G57M_TABLES), g57m_blocks_open(&p->local, d, G57M_LOCAL);
    const bool good = g57m_commands_keep(r->e.commands, p);
    struct mali_chain *const c = &r->e.recorder.chain;
    if (good) c->pool = &p->jobs.pool, c->descriptors = &p->tables.pool, c->local = &p->local.pool;
    g57m_drop(p);
    return good;
}

static void no_numbers(struct g57e_render *r) { r->e.recorder.number = r->e.recorder.number_end = 1; }
/* What was recorded becomes a piece. 'behind': the pass has to be cut there */
static bool piece(struct g57e_render *r, bool behind) {
    struct g57e_member *const m = r->member;
    if (r->e.recorder.chain.first) {
        if (!grow(&m->piece, m->pieces, &m->room, sizeof(*m->piece))) return no_memory(r);
        m->piece[m->pieces++] = (struct g57e_piece){.recorder = r->e.recorder, .drawn = r->pass.drawn, .cut = behind, .alone = r->alone};
    }
    g57e_fresh(&r->e), no_numbers(r);
    return r->pass.drawn = r->alone = false, memset(&r->pass.filler, 0, sizeof(r->pass.filler)), true;
}
/* This encoder can't go on as it is: it needs numbers for its jobs, or a new part */
static bool go_on(struct g57e_encoder *e) {
    struct g57e_render *const r = (struct g57e_render *)e;
    struct mali_recorder *const c = &e->recorder;
    if (!c->full || c->open || r->alone || c->number + MALI_DRAW_NUMBERS <= c->number_end) return piece(r, true); /* what nothing waits for yet would be forgotten with new numbers */
    const uint32_t from = atomic_fetch_add(&r->team->number, NUMBERS);
    if (from <= MALI_NUMBERS + 1 - NUMBERS) return c->number = from, c->number_end = from + NUMBERS, c->full = false, true;
    atomic_fetch_sub(&r->team->number, NUMBERS);
    if (!piece(r, true)) return false;
    return c->number_end = MALI_NUMBERS + 1, r->alone = true;
}

bool g57e_render_share(struct g57e_render *whole) {
    struct g57e_team *const t = calloc(1, sizeof(*t));
    if (!t) return no_memory(whole);
    g57m_object_init(&t->object, team_gone), pthread_mutex_init(&t->lock, NULL), atomic_init(&t->number, 1);
    whole->team = t;
    if (!whole->started) return false;
    whole->begun = mali_take(whole->e.recorder.chain.descriptors, MALI_TILER_BYTES, 64);
    if (!whole->begun.gpu) return no_memory(whole);
    return memcpy(whole->begun.cpu, whole->pass.begun.cpu, MALI_TILER_BYTES), true;
}
void g57e_render_join(struct g57e_render *r, struct g57e_render *whole) {
    struct g57e_team *const t = whole->team;
    struct g57e_member *const m = calloc(1, sizeof(*m));
    g57e_render_begin(r, whole->e.commands, whole->e.number);
    r->e.next = go_on;
    if (!t || !m) { free(m), no_memory(r); return; }
    pthread_mutex_lock(&t->lock);
    const bool good = grow(&t->member, t->members, &t->room, sizeof(*t->member)), late = t->ended;
    if (good) t->member[t->members++] = m;
    pthread_mutex_unlock(&t->lock);
    if (!good) { free(m), no_memory(r); return; }
    r->team = g57m_keep(t), r->member = m;
    if (late) invalid(r, "an encoder of a pass that has ended");
    if (!whole->started || r->e.failed) { r->e.failed = true; return; }
    if (!own_pools(r)) { no_memory(r); return; }
    r->pass = whole->pass, r->there = whole->there, r->visibility = whole->visibility, r->adds = whole->adds;
    memcpy(r->draw.viewport, whole->draw.viewport, sizeof(r->draw.viewport)), memcpy(r->draw.scissor, whole->draw.scissor, sizeof(r->draw.scissor));
    r->e.pass = &r->pass, no_numbers(r), r->started = true;
}

/* All that the encoders have left, in the order in which they were made */
static void put_together(struct g57e_render *r) {
    struct g57e_team *const t = r->team;
    struct g57e_encoder *const e = &r->e;
    bool all = true, next = false;
    pthread_mutex_lock(&t->lock);
    t->ended = true;
    for (uint32_t i = 0; i < t->members; i++) all &= t->member[i]->ended;
    pthread_mutex_unlock(&t->lock);
    if (!all) { invalid(r, "a pass that ends before one of its encoders"); return; }
    for (uint32_t i = 0; i < t->members; i++) { /* what they use counts for every part */
        const struct g57e_member *const m = t->member[i];
        for (uint32_t k = 0; k < m->uses.count; k++) {
            const struct g57m_use *const u = &m->uses.use[k];
            g57e_use(e, u->resource, u->access, u->offset, u->bytes, u->residency);
        }
        for (uint32_t k = 0; k < m->fences; k++) g57e_fence(e, m->fence[k].fence, m->fence[k].update);
        for (uint32_t k = 0; k < m->sums.count; k++) {
            if (!grow(&r->sums.sum, r->sums.count, &r->sums.room, sizeof(struct mali_sum))) { no_memory(r); return; }
            r->sums.sum[r->sums.count++] = m->sums.sum[k];
        }
    }
    for (uint32_t i = 0; i < t->members; i++) {
        for (uint32_t k = 0; k < t->member[i]->pieces && !e->failed; k++) {
            const struct g57e_piece *const p = &t->member[i]->piece[k];
            struct mali_recorder *const c = &e->recorder;
            const bool large = c->chain.jobs + p->recorder.chain.jobs > MALI_CHAIN_JOBS || (r->pass.drawn && c->geometry + p->recorder.geometry > r->pass.heap.size);
            if (c->chain.first && (next || p->alone || large) && !cut(e)) return;
            mali_recorder_join(c, &p->recorder), r->pass.drawn |= p->drawn, next = p->cut || p->alone;
        }
    }
}

/* ---- the end ---- */

static int by_place(const void *a, const void *b) {
    const uint64_t x = ((const struct mali_sum *)a)->to, y = ((const struct mali_sum *)b)->to;
    return (x > y) - (x < y);
}
/* A thread for each place in the program's buffer adds up what belongs there */
static void sum_up(struct g57e_render *r) {
    struct mali_sum *const s = r->sums.sum;
    const uint32_t n = r->sums.count;
    qsort(s, n, sizeof(*s), by_place);
    for (uint32_t i = 0, same; i < n; i += same) {
        for (same = 1; i + same < n && s[i + same].to == s[i].to; same++) {}
        s[i].count = same;
    }
    run(r, &SUM, s, n * (uint32_t)sizeof(*s), n);
}
/* A pass without draws still clears and resolves */
static bool does_something(struct g57e_render *r) {
    for (unsigned i = 0; i < G57E_TARGETS; i++) {
        const struct mali_target *const t = target(&r->pass, i);
        if (r->there >> i & 1 && ((t->clear && t->store) || t->resolved)) return true;
    }
    return r->e.recorder.chain.first;
}
void g57e_render_end(struct g57e_render *r) {
    struct g57e_encoder *const e = &r->e;
    struct g57e_member *const m = r->member;
    if (m) {
        if (!e->failed && r->started) piece(r, false);
        m->uses = e->uses, m->fence = e->fence, m->fences = e->fences, m->sums = r->sums;
        pthread_mutex_lock(&r->team->lock);
        m->ended = true;
        pthread_mutex_unlock(&r->team->lock);
        g57m_drop(r->team), r->team = NULL;
        return;
    }
    if (r->started && r->team && !e->failed) put_together(r);
    e->last = !r->sums.count;
    if (!e->failed && r->started && does_something(r)) g57e_pass_end(e);
    e->pass = NULL;
    if (r->sums.count && !e->failed) sum_up(r);
    g57e_end(e);
    free(r->sums.sum), g57m_drop(r->team);
    r->sums = (struct g57e_sums){0}, r->team = NULL;
}
