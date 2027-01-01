/* SPDX-License-Identifier: MIT */
/* Runs bi_emit_shift64 of shift64.patch on the CPU: the builder's instructions calculate at once. SHIFT64 is the function's text, cut out of bifrost_compile.c (check.sh) */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { uint32_t v, high; } bi_index;
typedef struct bi_builder bi_builder;
typedef enum { nir_op_ishl, nir_op_ushr, nir_op_ishr } nir_op;
enum { BI_CMPF_NE };
static uint64_t result;
static bi_index at(uint32_t v) { return (bi_index){v}; }
static bi_index bi_null(void) { return at(0xdeadbeef); }
static bi_index bi_zero(void) { return at(0); }
static bi_index bi_imm_u32(uint32_t v) { return at(v); }
static bi_index bi_imm_u8(uint8_t v) { return at(v); }
static bi_index bi_byte(bi_index a, unsigned n) { return at(a.v >> 8 * n & 255); }
static void bi_emit_split_i32(bi_builder *b, bi_index *to, bi_index from, unsigned n) { to[0] = at(from.v), to[1] = at(from.high); }
static void bi_emit_collect_to(bi_builder *b, bi_index to, bi_index *from, unsigned n) { result = (uint64_t)from[1].v << 32 | from[0].v; }
/* The GPU's: amounts count modulo 32 */
static uint32_t left(bi_index a, bi_index n) { return a.v << (n.v & 31); }
static bi_index bi_lshift_or_i32(bi_builder *b, bi_index a, bi_index c, bi_index n) { return at(left(a, n) | c.v); }
static bi_index bi_lshift_xor_i32(bi_builder *b, bi_index a, bi_index c, bi_index n) { return at(left(a, n) ^ c.v); }
static bi_index bi_lshift_and_i32(bi_builder *b, bi_index a, bi_index c, bi_index n) { return at(left(a, n) & c.v); }
static bi_index bi_rshift_or_i32(bi_builder *b, bi_index a, bi_index c, bi_index n, bool arith) { return at((arith ? (uint32_t)((int32_t)a.v >> (n.v & 31)) : a.v >> (n.v & 31)) | c.v); }
static bi_index bi_csel_i32(bi_builder *b, bi_index a, bi_index c, bi_index yes, bi_index no, int how) { return a.v != c.v ? yes : no; }
#include SHIFT64

int main(void) {
    unsigned long right = 0, wrong = 0;
    uint64_t v = 0x8000000000000001;
    for (unsigned i = 0; i < 20000; i++, v = v * 6364136223846793005 + 1442695040888963407)
        for (unsigned op = 0; op < 3; op++) for (unsigned n = 0; n < 130; n++) {
            const uint64_t is = op == nir_op_ishl ? v << (n & 63) : op == nir_op_ushr ? v >> (n & 63) : (uint64_t)((int64_t)v >> (n & 63));
            bi_emit_shift64(NULL, op, at(0), (bi_index){(uint32_t)v, v >> 32}, at(n));
            if (result == is) right++;
            else if (wrong++ < 3) printf("WRONG op %u, %#llx by %u: %#llx and not %#llx\n", op, (unsigned long long)v, n, (unsigned long long)result, (unsigned long long)is);
        }
    printf("shift64: %lu right, %lu wrong\n", right, wrong);
    return wrong != 0;
}
