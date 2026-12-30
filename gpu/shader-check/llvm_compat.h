/* Malum's translator is written for LLVM 23, whose C API has two branch opcodes. LLVM 22 has one, LLVMBr. */
#pragma once
#include <llvm-c/Core.h>
#include <llvm/Config/llvm-config.h>
#if LLVM_VERSION_MAJOR < 23
enum { LLVMUncondBr = 1001, LLVMCondBr = 1002 };
static inline int compat_opcode(LLVMValueRef i) {
    const int op = LLVMGetInstructionOpcode(i);
    return op != LLVMBr ? op : LLVMIsConditional(i) ? LLVMCondBr : LLVMUncondBr;
}
#define LLVMGetInstructionOpcode(i) compat_opcode(i)
#endif
