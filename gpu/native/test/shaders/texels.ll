; SPDX-License-Identifier: MIT
; texels: thread i reads texel in[i] of one texture buffer, and writes 7 i + 1 (and three numbers after it) to texel in[i] of another. Some are past the end.
;   out[i]: what it read, x to z, and how many texels the two have: the first, and 65,536 of the second
source_filename = "texels"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx14.0.0"

declare { <4 x i32>, i8 } @air.read_texture_buffer_1d.u.v4i32(ptr addrspace(1), i32, i32)
declare void @air.write_texture_buffer_1d.u.v4i32(ptr addrspace(1), i32, <4 x i32>, i32)
declare i32 @air.get_width_texture_buffer_1d(ptr addrspace(1))

define void @texels(ptr addrspace(1) %in, ptr addrspace(1) %out, ptr addrspace(1) %from, ptr addrspace(1) %to, i32 %i) {
  %i64 = zext i32 %i to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %in, i64 %i64
  %x = load i32, ptr addrspace(1) %p, align 4
  %r = tail call { <4 x i32>, i8 } @air.read_texture_buffer_1d.u.v4i32(ptr addrspace(1) %from, i32 %x, i32 1)
  %v = extractvalue { <4 x i32>, i8 } %r, 0
  %a = tail call i32 @air.get_width_texture_buffer_1d(ptr addrspace(1) %from)
  %b = tail call i32 @air.get_width_texture_buffer_1d(ptr addrspace(1) %to)
  %b1 = shl i32 %b, 16
  %ab = or i32 %a, %b1
  %w = insertelement <4 x i32> %v, i32 %ab, i64 3
  %q = getelementptr inbounds <4 x i32>, ptr addrspace(1) %out, i64 %i64
  store <4 x i32> %w, ptr addrspace(1) %q, align 16
  %i7 = mul i32 %i, 7
  %n = insertelement <4 x i32> poison, i32 %i7, i64 0
  %n4 = shufflevector <4 x i32> %n, <4 x i32> poison, <4 x i32> zeroinitializer
  %n5 = add <4 x i32> %n4, <i32 1, i32 2, i32 3, i32 4>
  tail call void @air.write_texture_buffer_1d.u.v4i32(ptr addrspace(1) %to, i32 %x, <4 x i32> %n5, i32 2)
  ret void
}

!air.kernel = !{!0}
!air.version = !{!10}
!0 = !{ptr @texels, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5, !6, !7}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"in"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"uint4", !"air.arg_name", !"out"}
!5 = !{i32 2, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"texture_buffer<uint, read>", !"air.arg_name", !"from"}
!6 = !{i32 3, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.write", !"air.arg_type_name", !"texture_buffer<uint, write>", !"air.arg_name", !"to"}
!7 = !{i32 4, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!10 = !{i32 2, i32 6, i32 0}
