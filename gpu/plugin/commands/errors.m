/* SPDX-License-Identifier: MIT */
/* What programs are told when something goes wrong. */
#include <stdio.h>

#include "objects.h"

static NSError *error(NSString *domain, NSInteger code, const char *text, NSError *below) {
    const id values[] = {[NSString stringWithUTF8String:text], below}, keys[] = {NSLocalizedDescriptionKey, NSUnderlyingErrorKey};
    return [NSError errorWithDomain:domain code:code userInfo:[NSDictionary dictionaryWithObjects:values forKeys:keys count:below ? 2 : 1]];
}
NSError *astro_command_error(NSInteger code, const char *text) { return error(MTLCommandBufferErrorDomain, code, text, nil); }
NSError *astro_library_error(NSInteger code, const char *text) { return error(MTLLibraryErrorDomain, code, text, nil); }

NSError *astro_end_error(const struct g57m_end *e) {
    static const struct { NSInteger code; const char *text; } results[] = {
        [G57_PAGE_FAULT] = {MTLCommandBufferErrorPageFault, "The GPU reached for memory that isn't there or that it may not use"},
        [G57_JOB_FAULT] = {MTLCommandBufferErrorInternal, "The GPU could not go on with a job"},
        [G57_HEAP_FULL] = {MTLCommandBufferErrorOutOfMemory, "There is too much geometry in one render pass"},
        [G57_NO_MEMORY] = {MTLCommandBufferErrorOutOfMemory, "There was no memory for the geometry of a render pass"},
        [G57_TOO_LONG] = {MTLCommandBufferErrorTimeout, "The GPU took too long"},
        [G57_LOST] = {MTLCommandBufferErrorInternal, "The GPU had to start again because of other work"},
        [G57_CANCELLED] = {MTLCommandBufferErrorInternal, "It was cancelled"},
        [G57_GPU_GONE] = {MTLCommandBufferErrorDeviceRemoved, "The GPU is gone"},
    };
    if (e->error) {
        const NSInteger code = e->error == G57M_NO_MEMORY ? MTLCommandBufferErrorOutOfMemory
                             : e->error == G57M_INVALID ? MTLCommandBufferErrorInvalidResource : MTLCommandBufferErrorInternal;
        return astro_command_error(code, e->why);
    }
    if (e->result == G57_OK) return nil;
    const uint32_t result = e->result <= G57_GPU_GONE ? e->result : G57_JOB_FAULT;
    char text[240], encoder[24] = "";
    if (e->encoder != ~0u) snprintf(encoder, sizeof(encoder), ", encoder %u", e->encoder);
    snprintf(text, sizeof(text), "Result %u, status 0x%x, address 0x%llx%s", e->result, e->status, (unsigned long long)e->address, encoder);
    return error(MTLCommandBufferErrorDomain, results[result].code, results[result].text, error(@"AstroG57Error", e->result, text, nil));
}
