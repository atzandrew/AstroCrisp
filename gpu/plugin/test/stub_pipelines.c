/* SPDX-License-Identifier: MIT */
/* In place of pipelines/: it opens, and there are no kernels */
#include "g57m_pipeline.h"

bool g57m_pipelines_open(struct g57m_device *d, const char *folder) { return d->pipelines = NULL, true; }
void g57m_pipelines_close(struct g57m_device *d) {}
const struct g57m_compute_pipeline *g57m_builtin(struct g57m_device *d, const struct g57m_builtin *b, const void *parameter) { return NULL; }
