/* SPDX-License-Identifier: MIT */
/* The driver's own kernels: NIR from a builder becomes a function like all others.
 *
 * The NIR has a group size in its info, or 'workgroup_size_variable'. It finds what is bound as the translator's functions do: the address of [[buffer(n)]] is
 * nir_load_push_constant(b, 1, 64, nir_imm_int(b, 0), .base = 8 * n, .range = 8), a texture or sampler is its plain number. */
#pragma once
#include "mali_compile.h"

/* 'nir' is gone afterwards */
bool mali_builtin_compile(struct nir_shader *nir, struct mali_function *out, char *err, size_t err_size);
