; struct In { float4 tint [[flat]]; }; fragment float4 tint(In in [[stage_in]]) { return in.tint; }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define <4 x float> @tint(<4 x float> %tint) {
  ret <4 x float> %tint
}
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @tint, !2, !4}
!2 = !{!3}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!4 = !{!5}
!5 = !{i32 0, !"air.fragment_input", !"generated(4tintDv4_f)", !"air.flat", !"air.arg_type_name", !"float4", !"air.arg_name", !"tint"}
