; kernel void write(texture2d<float, access::write> t [[texture(0)]], uint2 at [[thread_position_in_grid]])
; { uint n = at.x * 3 + at.y; t.write(float4(n, n + 1, n + 2, n + 3) / 255, at); }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @write(ptr addrspace(1) %t, <2 x i32> %at) {
  %x = extractelement <2 x i32> %at, i64 0
  %y = extractelement <2 x i32> %at, i64 1
  %x3 = mul i32 %x, 3
  %n = add i32 %x3, %y
  %i = insertelement <4 x i32> undef, i32 %n, i64 0
  %s = shufflevector <4 x i32> %i, <4 x i32> undef, <4 x i32> zeroinitializer
  %k = add <4 x i32> %s, <i32 0, i32 1, i32 2, i32 3>
  %f = tail call <4 x float> @air.convert.f.v4f32.u.v4i32(<4 x i32> %k)
  %c = fdiv <4 x float> %f, <float 255.0, float 255.0, float 255.0, float 255.0>
  tail call void @air.write_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> %at, <4 x float> %c, i32 0, i32 2)
  ret void
}
declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32, i32)
declare <4 x float> @air.convert.f.v4f32.u.v4i32(<4 x i32>)
!air.version = !{!0}
!air.kernel = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @write, !2, !3}
!2 = !{}
!3 = !{!4, !5}
!4 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"t"}
!5 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"at"}
