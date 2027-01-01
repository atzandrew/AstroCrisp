/* SPDX-License-Identifier: MIT */
/* AIR for tests from text (gpu/native/test/shaders), so that nothing has to be built before */
#pragma once
#include <llvm-c/BitWriter.h>
#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct air { void *data; size_t size; };
static struct air air_of_text(const char *text, const char *name) {
    LLVMContextRef c = LLVMContextCreate();
    LLVMModuleRef m;
    char *why = NULL;
    if (LLVMParseIRInContext(c, LLVMCreateMemoryBufferWithMemoryRangeCopy(text, strlen(text), name), &m, &why)) fprintf(stderr, "%s: %s\n", name, why), exit(2);
    LLVMMemoryBufferRef b = LLVMWriteBitcodeToMemoryBuffer(m);
    struct air a = {malloc(LLVMGetBufferSize(b)), LLVMGetBufferSize(b)};
    memcpy(a.data, LLVMGetBufferStart(b), a.size);
    LLVMDisposeMemoryBuffer(b), LLVMDisposeModule(m), LLVMContextDispose(c);
    return a;
}
__attribute__((unused)) static struct air air_of_file(const char *name) { /* in gpu/native/test/shaders */
    char path[300];
    snprintf(path, sizeof(path), "/ac/gpu/native/test/shaders/%s.ll", name);
    FILE *f = fopen(path, "rb");
    if (!f) perror(path), exit(2);
    static char text[1 << 20];
    text[fread(text, 1, sizeof(text) - 1, f)] = 0, fclose(f);
    return air_of_text(text, name);
}
