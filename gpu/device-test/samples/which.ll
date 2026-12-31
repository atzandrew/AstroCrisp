; fragment float4 which(uint id [[primitive_id]]) { return float4(id, .5, 0, 1); }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define <4 x float> @which(i32 %id) {
  %f = tail call float @air.convert.f.f32.u.i32(i32 %id)
  %c = insertelement <4 x float> <float poison, float 5.000000e-01, float 0.000000e+00, float 1.000000e+00>, float %f, i64 0
  ret <4 x float> %c
}
declare float @air.convert.f.f32.u.i32(i32)
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @which, !2, !4}
!2 = !{!3}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!4 = !{!5}
!5 = !{i32 0, !"air.primitive_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
