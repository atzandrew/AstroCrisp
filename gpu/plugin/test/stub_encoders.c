/* SPDX-License-Identifier: MIT */
/* In place of encoders/: it opens, and there is nothing to encode with */
#include "stub.h"

bool g57m_encoding_open(struct g57m_device *d) { return d->encoding = NULL, true; }
void g57m_encoding_close(struct g57m_device *d) {}
const struct mali_gpu *g57m_gpu(struct g57m_device *d) { return NULL; }
struct g57m_stacks *g57m_stacks(struct g57m_device *d, uint32_t bytes) { return NULL; }
