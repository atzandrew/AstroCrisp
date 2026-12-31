"""far_spills.py OUT.ll: a kernel with 2200 vectors of 16 bytes that live at the same time.

The GPU has registers for 16 of them. The others are spilled, to more than 32 KB of each thread's memory, which is as far as a load's
offset reaches (../../shader-check/mesa-far-spills.patch). All are read first and then mixed in the other order, so each one counts."""
import sys

VALUES = 2200
o = ['target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"',
     'target triple = "air64_v28-apple-macosx26.0.0"',
     'define void @far_spills(ptr addrspace(1) %in, ptr addrspace(1) %out, i32 %thread) {', '  %row = mul i32 %thread, 7']
last = '%row'
for i in range(VALUES):  # each place depends on the value before, so the reads stay in this order
    o += [f'  %i{i} = add i32 {last}, {i}', f'  %w{i} = and i32 %i{i}, 255', f'  %x{i} = zext i32 %w{i} to i64',
          f'  %p{i} = getelementptr inbounds <4 x i32>, ptr addrspace(1) %in, i64 %x{i}', f'  %v{i} = load <4 x i32>, ptr addrspace(1) %p{i}, align 16',
          f'  %e{i} = extractelement <4 x i32> %v{i}, i64 {i % 4}']
    last = f'%e{i}'
last = '%v0'
for i in reversed(range(VALUES)):
    o += [f'  %m{i} = mul <4 x i32> {last}, <i32 31, i32 33, i32 35, i32 37>', f'  %s{i} = xor <4 x i32> %m{i}, %v{i}']
    last = f'%s{i}'
o += ['  %t = zext i32 %thread to i64', '  %r = getelementptr inbounds <4 x i32>, ptr addrspace(1) %out, i64 %t', f'  store <4 x i32> {last}, ptr addrspace(1) %r, align 16',
      '  ret void', '}', '!air.version = !{!0}', '!air.language_version = !{!9}', '!air.kernel = !{!1}', '!0 = !{i32 2, i32 8, i32 0}', '!9 = !{!"Metal", i32 4, i32 0, i32 0}',
      '!1 = !{ptr @far_spills, !2, !3}', '!2 = !{}', '!3 = !{!4, !5, !6}']
for n, (k, name) in enumerate((("read", "in"), ("read_write", "out"))):
    o.append(f'!{4 + n} = !{{i32 {n}, !"air.buffer", !"air.location_index", i32 {n}, i32 1, !"air.{k}", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, '
             f'!"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"uint4", !"air.arg_name", !"{name}"}}')
o.append('!6 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"thread"}')
open(sys.argv[1], "w").write("\n".join(o) + "\n")
