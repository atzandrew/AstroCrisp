; struct out { float4 color [[color(0)]]; float depth [[depth(greater)]]; };
; fragment out greater(float4 at [[position]], constant float4 &color [[buffer(0)]]) { return {color, at.z * 0.5 + 0.5}; }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define <{ <4 x float>, float }> @greater(<4 x float> %at, ptr addrspace(2) %color) {
  %v = load <4 x float>, ptr addrspace(2) %color, align 16
  %z = extractelement <4 x float> %at, i64 2
  %h = fmul float %z, 5.000000e-01
  %d = fadd float %h, 5.000000e-01
  %r0 = insertvalue <{ <4 x float>, float }> undef, <4 x float> %v, 0
  %r = insertvalue <{ <4 x float>, float }> %r0, float %d, 1
  ret <{ <4 x float>, float }> %r
}
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @greater, !2, !5}
!2 = !{!3, !4}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
!4 = !{!"air.depth", !"air.depth_qualifier", !"air.greater", !"air.arg_type_name", !"float", !"air.arg_name", !"depth"}
!5 = !{!6, !7}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!7 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"color"}
