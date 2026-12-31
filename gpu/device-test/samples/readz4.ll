; kernel void readz4(depth2d_ms<float, read> t [[texture(0)]], device float4 *out [[buffer(0)]], constant uint &width [[buffer(1)]], uint3 at [[thread_position_in_grid]])
; { out[(at.y * width + at.x) * 4 + at.z] = float4(t.read(at.xy, at.z), 0, 0, 1); }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @readz4(ptr addrspace(1) %t, ptr addrspace(1) %out, ptr addrspace(2) %width, <3 x i32> %at) {
  %s = tail call ptr addrspace(2) @air.get_read_sampler()
  %xy = shufflevector <3 x i32> %at, <3 x i32> undef, <2 x i32> <i32 0, i32 1>
  %x = extractelement <3 x i32> %at, i64 0
  %y = extractelement <3 x i32> %at, i64 1
  %z = extractelement <3 x i32> %at, i64 2
  %w = load i32, ptr addrspace(2) %width, align 4
  %r = tail call { float, i8 } @air.read_depth_2d_ms.f32(ptr addrspace(1) %t, ptr addrspace(2) %s, i32 1, <2 x i32> %xy, i32 %z, i32 1)
  %e = extractvalue { float, i8 } %r, 0
  %v = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %e, i64 0
  %row = mul i32 %y, %w
  %n = add i32 %row, %x
  %n4 = mul i32 %n, 4
  %k = add i32 %n4, %z
  %k64 = zext i32 %k to i64
  %p = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 %k64
  store <4 x float> %v, ptr addrspace(1) %p, align 16
  ret void
}
declare ptr addrspace(2) @air.get_read_sampler()
declare { float, i8 } @air.read_depth_2d_ms.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x i32>, i32, i32)
declare <4 x float> @air.convert.f.v4f32.u.v4i32(<4 x i32>)
!air.version = !{!0}
!air.kernel = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @readz4, !2, !3}
!2 = !{}
!3 = !{!4, !5, !6, !7}
!4 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"depth2d_ms<float, read>", !"air.arg_name", !"t"}
!5 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}
!6 = !{i32 2, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"width"}
!7 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"at"}
