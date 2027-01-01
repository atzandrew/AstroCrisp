; struct Two { float4 a [[color(0), index(0)]]; float4 b [[color(0), index(1)]]; };
; fragment Two two_colors(constant float4 &color [[buffer(0)]]) { return {color, color.wzxy}; }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define { <4 x float>, <4 x float> } @two_colors(ptr addrspace(2) %color) {
  %a = load <4 x float>, ptr addrspace(2) %color, align 16
  %b = shufflevector <4 x float> %a, <4 x float> poison, <4 x i32> <i32 3, i32 2, i32 0, i32 1>
  %r0 = insertvalue { <4 x float>, <4 x float> } undef, <4 x float> %a, 0
  %r = insertvalue { <4 x float>, <4 x float> } %r0, <4 x float> %b, 1
  ret { <4 x float>, <4 x float> } %r
}
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @two_colors, !2, !5}
!2 = !{!3, !4}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"a"}
!4 = !{!"air.render_target", i32 0, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"b"}
!5 = !{!6}
!6 = !{i32 0, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
