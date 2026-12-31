; fragment float4 each(uint s [[sample_id]]) { return float4(s / 4.0, 1 - s / 4.0, s == 2, 1); }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define <4 x float> @each(i32 %s) {
  %f = tail call fast float @air.convert.f.f32.u.i32(i32 %s)
  %q = fmul float %f, 2.500000e-01
  %r = fsub float 1.000000e+00, %q
  %c = icmp eq i32 %s, 2
  %b = select i1 %c, float 1.000000e+00, float 0.000000e+00
  %v0 = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.000000e+00>, float %q, i64 0
  %v1 = insertelement <4 x float> %v0, float %r, i64 1
  %v2 = insertelement <4 x float> %v1, float %b, i64 2
  ret <4 x float> %v2
}
declare float @air.convert.f.f32.u.i32(i32)
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @each, !2, !4}
!2 = !{!3}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!4 = !{!5}
!5 = !{i32 0, !"air.sample_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"s"}
