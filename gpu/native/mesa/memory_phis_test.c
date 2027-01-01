/* SPDX-License-Identifier: MIT */
/* memory-phis.patch: phis in memory become copies, one after the other, and have to do what phis do: all at the same time. Random loops with values in slots and in
 * registers that change places: the code is calculated here, and so is what the phis say. */
#include <stdio.h>
#include "bi_ra.c"

enum { PHIS = 24, FRESH = 12, AFTER = 4, BLOCKS = 4, REGISTERS = 1 << 14, WORDS = 1 << 15 };
static uint32_t seed = 1, registers[REGISTERS][4], memory[WORDS];
static uint32_t any(uint32_t below) { return seed = seed * 1664525u + 1013904223u, (seed >> 8) % below; }

static uint32_t value_of(bi_index i) {
    if (i.type == BI_INDEX_NORMAL) return assert(i.value < REGISTERS && i.offset < 4 && !i.memory), registers[i.value][i.offset];
    if (i.type == BI_INDEX_CONSTANT) return i.value;
    assert(i.type == BI_INDEX_FAU);
    return 0; /* the number 0, and where the slots begin */
}
static bool calculate(bi_block *block) {
    bi_foreach_instr_in_block(block, I) {
        if (I->op == BI_OPCODE_MOV_I32) registers[I->dest[0].value][I->dest[0].offset] = value_of(I->src[0]);
        else if (I->op == BI_OPCODE_IADD_IMM_I32) registers[I->dest[0].value][I->dest[0].offset] = value_of(I->src[0]) + I->index;
        else if (op_is_load(I->op)) for (unsigned i = 0; i < bi_count_write_registers(I, 0); i++) registers[I->dest[0].value][i] = memory[(value_of(I->src[0]) + I->byte_offset) / 4 + i];
        else if (op_is_store(I->op)) for (unsigned i = 0; i < bi_count_read_registers(I, 0); i++) { bi_index v = I->src[0]; v.offset += i, memory[(value_of(I->src[1]) + I->byte_offset) / 4 + i] = value_of(v); }
        else return false;
    }
    return true;
}

int main(void) {
    unsigned wrong = 0, right = 0, circles = 0;
    for (unsigned round = 0; round < 20000; round++) {
        bi_context *const ctx = rzalloc(NULL, bi_context);
        static struct pan_compile_inputs inputs;
        bi_block *block[BLOCKS];
        list_inithead(&ctx->blocks), ctx->inputs = &inputs, ctx->arch = 9;
        for (unsigned i = 0; i < BLOCKS; i++) {
            block[i] = rzalloc(ctx, bi_block), block[i]->index = ctx->num_blocks++;
            util_dynarray_init(&block[i]->predecessors, block[i]), list_inithead(&block[i]->instructions), list_addtail(&block[i]->link, &ctx->blocks);
        }
        bi_block_add_successor(block[0], block[1]), bi_block_add_successor(block[1], block[2]), bi_block_add_successor(block[1], block[3]), bi_block_add_successor(block[2], block[1]);
        const unsigned count = 1 + any(PHIS), far = any(2) * 0x9000;
        struct { bi_index at; unsigned words; } v[PHIS + FRESH], last[AFTER];
        for (unsigned i = 0; i < count + FRESH; i++) {
            v[i].words = i < count ? 1 + any(4) : 1 + (i - count) % 4, v[i].at = bi_temp(ctx);
            if (any(4)) v[i].at.memory = true, v[i].at.value = far + 16 * i;
            for (unsigned w = 0; w < 4; w++) *(v[i].at.memory ? &memory[v[i].at.value / 4 + w] : &registers[v[i].at.value][w]) = i * 16 + w + (round << 12);
        }
        bi_builder b = bi_init_builder(ctx, bi_after_block(block[1]));
        int source[PHIS][2];
        uint32_t number[PHIS][2];
        for (unsigned i = 0; i < count; i++) {
            bi_instr *const I = bi_phi_to(&b, v[i].at, 2);
            I->table = v[i].words;
            for (unsigned e = 0; e < 2; e++) {
                unsigned s = any(count + FRESH); /* the first time only from outside */
                for (unsigned n = 0; n < 200 && ((!e && s < count) || v[s].words != v[i].words); n++) s = any(count + FRESH);
                const bool constant = !any(8) || (!e && s < count) || v[s].words != v[i].words;
                source[i][e] = constant ? -1 : (int)s, number[i][e] = any(1000);
                I->src[bi_predecessor_index(block[1], block[2 * e])] = constant ? bi_imm_u32(number[i][e]) : v[s].at;
            }
        }
        /* Behind the loop: phis with one source, whose block begins with the copies */
        b.cursor = bi_after_block(block[3]);
        unsigned of[AFTER];
        for (unsigned i = 0; i < AFTER; i++) {
            of[i] = any(count + FRESH), last[i].at = bi_temp(ctx), last[i].words = v[of[i]].words;
            if (any(2)) last[i].at.memory = true, last[i].at.value = far + 16 * (count + FRESH + i);
            bi_instr *const I = bi_phi_to(&b, last[i].at, 1);
            I->table = last[i].words, I->src[0] = v[of[i]].at;
        }
        /* Two uses: a value with one is renamed, and then it isn't where we look for it */
        for (unsigned i = 0; i < 2 * count; i++) if (!v[i / 2].at.memory) bi_mov_i32_to(&b, bi_temp(ctx), v[i / 2].at);
        uint32_t now[PHIS + FRESH][4], next[PHIS][4];
        for (unsigned i = 0; i < count + FRESH; i++) for (unsigned w = 0; w < 4; w++) now[i][w] = i * 16 + w + (round << 12);
        bi_out_of_ssa(ctx);
        bool good = calculate(block[0]);
        for (unsigned turn = 0; turn < 4 && good; turn++) {
            const unsigned e = turn > 0;
            for (unsigned i = 0; i < count; i++) for (unsigned w = 0; w < v[i].words; w++) next[i][w] = source[i][e] >= 0 ? now[source[i][e]][w] : w ? 0 : number[i][e];
            memcpy(now, next, sizeof(next[0]) * count);
            good = (!e || calculate(block[2])) && calculate(block[1]);
            for (unsigned i = 0; i < count + FRESH; i++) for (unsigned w = 0; w < v[i].words; w++) good &= (v[i].at.memory ? memory[v[i].at.value / 4 + w] : registers[v[i].at.value][w]) == now[i][w];
        }
        good &= calculate(block[3]);
        for (unsigned i = 0; i < AFTER; i++) for (unsigned w = 0; w < last[i].words; w++) good &= (last[i].at.memory ? memory[last[i].at.value / 4 + w] : registers[last[i].at.value][w]) == now[of[i]][w];
        for (unsigned i = 0; i < count; i++) for (unsigned k = source[i][1], n = 0; k < count && n < count && source[k][1] != (int)k; k = source[k][1], n++) if (k == i) { circles++; break; }
        good ? right++ : wrong++;
        ralloc_free(ctx);
    }
    printf("memory phis: %u loops right, %u wrong, %u phis in circles%s\n", right, wrong, circles, wrong ? ": WRONG" : "");
    return wrong || circles < 1000;
}
