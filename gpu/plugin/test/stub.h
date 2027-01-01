/* SPDX-License-Identifier: MIT */
/* What stands in for a part that a test leaves out (PARTS of build.sh): the least that the others can work with, and something for tests to look at */
#pragma once
#include "g57m.h"

/* stub_commands.m: units are kept as they come, and stub_run() gives them to the kernel one after the other, each as a submission of its own, and waits. Returns
 * the first record that isn't G57_OK, or one that is. Afterwards the command buffer is as new */
struct stub_unit { struct g57_item item; struct g57m_use *use; struct g57m_fence_use *fence; uint32_t uses, fences, encoder; bool after_last; };
const struct stub_unit *stub_units(struct g57m_commands *c, uint32_t *count);
struct g57_record stub_run(struct g57m_commands *c);
enum g57m_error stub_error(struct g57m_commands *c, const char **why);
struct g57m_queue *stub_queue(struct g57m_device *d);
void stub_queue_free(struct g57m_queue *q);
void stub_commands_free(struct g57m_commands *c);
