; fragment float4 where4(float4 at [[position]], uint s [[sample_id]]) { at.z += s; return at; }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define <4 x float> @where4(<4 x float> %at, i32 %s) {
  %f = tail call fast float @air.convert.f.f32.u.i32(i32 %s)
  %z = extractelement <4 x float> %at, i64 2
  %y = fadd float %z, %f
  %v = insertelement <4 x float> %at, float %y, i64 2
  ret <4 x float> %v
}
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @where4, !2, !4}
!2 = !{!3}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!6 = !{i32 1, !"air.sample_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"s"}
declare float @air.convert.f.f32.u.i32(i32)
