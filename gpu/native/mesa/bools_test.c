/* SPDX-License-Identifier: MIT */
/* narrow-bools.patch: a loop whose phi has a boolean of 16 bits from above and one of 32 bits from its own end. NIR's own validation ends the program if it isn't valid afterwards */
#include <stdio.h>

#include "compiler/glsl_types.h"
#include "nir_builder.h"

bool pan_nir_lower_bool_to_bitsize(nir_shader *shader);
int main(void) {
    static const nir_shader_compiler_options options = {0};
    glsl_type_singleton_init_or_ref();
    nir_builder s = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "bools"), *const b = &s;
    nir_def *const id = nir_channel(b, nir_load_global_invocation_id(b, 32), 0);
    nir_variable *const v = nir_local_variable_create(b->impl, glsl_bool_type(), "v");
    nir_store_var(b, v, nir_ult_imm(b, nir_u2u16(b, id), 9), 1);
    nir_loop *const loop = nir_push_loop(b);
    nir_break_if(b, nir_load_var(b, v));
    nir_store_var(b, v, nir_ult_imm(b, nir_load_global(b, 1, 32, nir_imm_int64(b, 64)), 5), 1);
    nir_pop_loop(b, loop);
    nir_store_global(b, id, nir_imm_int64(b, 64));
    nir_lower_vars_to_ssa(s.shader), nir_validate_shader(s.shader, "before");
    pan_nir_lower_bool_to_bitsize(s.shader), nir_validate_shader(s.shader, "after");
    unsigned narrowed = 0;
    nir_foreach_block(block, b->impl) nir_foreach_instr(i, block) narrowed += i->type == nir_instr_type_alu && nir_instr_as_alu(i)->op == nir_op_u2u16;
    printf("bools: %s\n", narrowed == 2 ? "right" : "WRONG, this looks at nothing"); /* the test's own, and the phi's */
    return narrowed != 2;
}
