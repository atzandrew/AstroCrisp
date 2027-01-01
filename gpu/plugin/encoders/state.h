/* SPDX-License-Identifier: MIT */
/* Metal's numbers for drawing, in the words of mali_jobs.h. The only place where they are translated */
#pragma once
#include "g57m_pipeline.h"

/* With Metal's numbers, which mali_depth has as well. False: one of them doesn't exist */
struct g57e_face { uint64_t compare, fail, depth_fail, pass; uint32_t read, write; };
struct g57e_depth { struct g57m_depth_state state; struct mali_depth only_depth, only_stencil; }; /* ... for passes that don't have both */
bool g57e_depth_set(struct g57e_depth *d, uint64_t compare, bool write, const struct g57e_face *front, const struct g57e_face *back); /* NULL: a face without a test */
/* What draws get in a pass with these targets. NULL: nothing is tested. 's' may be NULL */
const struct mali_depth *g57e_depth_for(const struct g57m_depth_state *s, bool depth, bool stencil);

enum g57e_load { G57E_DONT_LOAD, G57E_LOAD, G57E_CLEAR };                                                      /* MTLLoadAction */
enum g57e_store { G57E_DONT_STORE, G57E_STORE, G57E_RESOLVE, G57E_STORE_AND_RESOLVE, G57E_LATER, G57E_STORE_CUSTOM }; /* MTLStoreAction */
/* As the tiles take it: integers as such, the rest as float */
void g57e_clear_color(float to[4], uint32_t format, const double color[4]);

bool g57e_primitive(uint64_t metal, uint8_t *mode); /* MTLPrimitiveType to enum mesa_prim */
/* False: numbers that are none, or far outside of any target. Nothing is to be seen then */
bool g57e_viewport(float to[6], const double v[6]);
