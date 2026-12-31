; kernel void blocks(texture2d_array<float> t [[texture(0)]], device float4 *out [[buffer(0)]], constant uint3 &size [[buffer(1)]], uint3 at [[thread_position_in_grid]])
; { out[at.y * size.x + at.x] = t.read(at.xy, size.z, size.y); } (width, level, slice)
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @blocks(ptr addrspace(1) %t, ptr addrspace(1) %out, ptr addrspace(2) %size, <3 x i32> %at) {
  %xy = shufflevector <3 x i32> %at, <3 x i32> undef, <2 x i32> <i32 0, i32 1>
  %x = extractelement <3 x i32> %at, i64 0
  %y = extractelement <3 x i32> %at, i64 1
  %w = load i32, ptr addrspace(2) %size, align 4
  %pl = getelementptr inbounds i32, ptr addrspace(2) %size, i64 1
  %l = load i32, ptr addrspace(2) %pl, align 4
  %ps = getelementptr inbounds i32, ptr addrspace(2) %size, i64 2
  %s = load i32, ptr addrspace(2) %ps, align 4
  %r = tail call { <4 x float>, i8 } @air.read_texture_2d_array.v4f32(ptr addrspace(1) %t, <2 x i32> %xy, i32 %s, i32 %l, i32 0)
  %v = extractvalue { <4 x float>, i8 } %r, 0
  %row = mul i32 %y, %w
  %k = add i32 %row, %x
  %k64 = zext i32 %k to i64
  %p = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 %k64
  store <4 x float> %v, ptr addrspace(1) %p, align 16
  ret void
}
declare { <4 x float>, i8 } @air.read_texture_2d_array.v4f32(ptr addrspace(1), <2 x i32>, i32, i32, i32)
!air.version = !{!0}
!air.kernel = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @blocks, !2, !3}
!2 = !{}
!3 = !{!4, !5, !6, !7}
!4 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"texture2d_array<float, read>", !"air.arg_name", !"t"}
!5 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}
!6 = !{i32 2, !"air.buffer", !"air.buffer_size", i32 12, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 12, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"packed_uint3", !"air.arg_name", !"size"}
!7 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"at"}
