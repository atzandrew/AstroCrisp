/* SPDX-License-Identifier: MIT */
#include "state.h"

#include <math.h>
#include <string.h>

#include "compiler/shader_enums.h"
#include "util/format/u_format.h"

enum { ALWAYS = 7 };

static bool face(struct mali_stencil *to, const struct g57e_face *f) {
    *to = (struct mali_stencil){.compare = ALWAYS};
    if (!f) return true;
    if (f->compare > 7 || f->fail > 7 || f->depth_fail > 7 || f->pass > 7) return false;
    *to = (struct mali_stencil){(uint8_t)f->compare, (uint8_t)f->fail, (uint8_t)f->depth_fail, (uint8_t)f->pass, (uint8_t)f->read, (uint8_t)f->write};
    return true;
}
static bool tests(const struct mali_stencil *s) { return s->compare != ALWAYS || s->fail || s->depth_fail || s->pass; }
bool g57e_depth_set(struct g57e_depth *d, uint64_t compare, bool write, const struct g57e_face *front, const struct g57e_face *back) {
    struct mali_depth *const z = &d->state.depth;
    if (compare > 7 || !face(&z->front, front) || !face(&z->back, back)) return false;
    z->compare = (uint8_t)compare, z->write = write, z->stencil = tests(&z->front) || tests(&z->back);
    d->only_depth = *z, d->only_depth.stencil = false;
    d->only_stencil = *z, d->only_stencil.compare = ALWAYS, d->only_stencil.write = false;
    return true;
}
const struct mali_depth *g57e_depth_for(const struct g57m_depth_state *s, bool depth, bool stencil) {
    const struct g57e_depth *const d = (const struct g57e_depth *)s;
    return !d || (!depth && !stencil) ? NULL : !stencil ? &d->only_depth : !depth ? &d->only_stencil : &d->state.depth;
}

void g57e_clear_color(float to[4], uint32_t format, const double color[4]) {
    const bool whole = util_format_is_pure_integer(format), below = util_format_is_pure_sint(format);
    for (unsigned i = 0; i < 4; i++) {
        const double c = color[i] == color[i] ? color[i] : 0;
        const uint32_t u = c <= 0 ? 0 : c >= UINT32_MAX ? UINT32_MAX : (uint32_t)c;
        const int32_t s = c <= INT32_MIN ? INT32_MIN : c >= INT32_MAX ? INT32_MAX : (int32_t)c;
        const float f = (float)color[i];
        memcpy(&to[i], whole ? below ? (const void *)&s : &u : (const void *)&f, 4);
    }
}

bool g57e_primitive(uint64_t metal, uint8_t *mode) {
    static const uint8_t is[] = {MESA_PRIM_POINTS, MESA_PRIM_LINES, MESA_PRIM_LINE_STRIP, MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP};
    return metal < sizeof(is) && (*mode = is[metal], true);
}
bool g57e_viewport(float to[6], const double v[6]) {
    bool good = true;
    for (unsigned i = 0; i < 6; i++) good &= fabs(v[i]) < 1e6; /* not so for NaN */
    for (unsigned i = 0; i < 6; i++) to[i] = good ? (float)v[i] : 0;
    return good;
}
