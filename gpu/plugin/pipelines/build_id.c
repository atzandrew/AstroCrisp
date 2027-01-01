/* SPDX-License-Identifier: MIT */
#include "build_id.h"

#include <string.h>

#ifdef __APPLE__
#include <dlfcn.h>
#include <mach-o/loader.h>

bool g57m_build_id(uint8_t to[32]) {
    Dl_info in;
    memset(to, 0, 32);
    if (!dladdr((const void *)g57m_build_id, &in) || !in.dli_fbase) return false;
    const struct mach_header_64 *const h = in.dli_fbase;
    if (h->magic != MH_MAGIC_64) return false;
    const struct load_command *c = (const void *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; i++, c = (const void *)((const char *)c + c->cmdsize))
        if (c->cmd == LC_UUID) return memcpy(to, ((const struct uuid_command *)c)->uuid, 16), true;
    return false;
}
#else
#include <link.h>

struct search { uint8_t *to; bool found; };
static int look(struct dl_phdr_info *in, size_t size, void *data) {
    struct search *const s = data;
    bool here = false;
    (void)size;
    for (int i = 0; i < in->dlpi_phnum; i++) {
        const ElfW(Phdr) *const p = &in->dlpi_phdr[i];
        here |= p->p_type == PT_LOAD && (uintptr_t)look - (in->dlpi_addr + p->p_vaddr) < p->p_memsz;
    }
    for (int i = 0; here && i < in->dlpi_phnum; i++) {
        const ElfW(Phdr) *const p = &in->dlpi_phdr[i];
        const uint8_t *at = (const uint8_t *)(in->dlpi_addr + p->p_vaddr), *const end = at + p->p_memsz;
        while (p->p_type == PT_NOTE && at + sizeof(ElfW(Nhdr)) <= end) {
            const ElfW(Nhdr) *const n = (const void *)at;
            const uint8_t *const name = at + sizeof(*n), *const value = name + ((n->n_namesz + 3) & ~3u);
            if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && !memcmp(name, "GNU", 4)) return memcpy(s->to, value, n->n_descsz < 32 ? n->n_descsz : 32), s->found = true, 1;
            at = value + ((n->n_descsz + 3) & ~3u);
        }
    }
    return here;
}
bool g57m_build_id(uint8_t to[32]) {
    struct search s = {to, false};
    memset(to, 0, 32);
    dl_iterate_phdr(look, &s);
    return s.found;
}
#endif
