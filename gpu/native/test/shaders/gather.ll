; struct Out { float4 a [[color(0)]]; float4 b [[color(1)]]; };
; fragment Out gather(float2 uv, float2 lin [[center_no_perspective]], uint which [[flat]], float3 tint, float gone)
; { return {float4(uv, lin), float4(which, tint) + gone}; }
; No vertex function here writes 'gone': it is 0.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define { <4 x float>, <4 x float> } @gather(<2 x float> %uv, <2 x float> %lin, i32 %which, <3 x float> %tint, float %gone) {
  %a = shufflevector <2 x float> %uv, <2 x float> %lin, <4 x i32> <i32 0, i32 1, i32 2, i32 3>
  %f = tail call float @air.convert.f.f32.u.i32(i32 %which)
  %t = shufflevector <3 x float> %tint, <3 x float> poison, <4 x i32> <i32 poison, i32 0, i32 1, i32 2>
  %b = insertelement <4 x float> %t, float %f, i64 0
  %g0 = insertelement <4 x float> poison, float %gone, i64 0
  %g = shufflevector <4 x float> %g0, <4 x float> poison, <4 x i32> zeroinitializer
  %c = fadd <4 x float> %b, %g
  %r0 = insertvalue { <4 x float>, <4 x float> } undef, <4 x float> %a, 0
  %r = insertvalue { <4 x float>, <4 x float> } %r0, <4 x float> %c, 1
  ret { <4 x float>, <4 x float> } %r
}
declare float @air.convert.f.f32.u.i32(i32)
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @gather, !2, !5}
!2 = !{!3, !4}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"a"}
!4 = !{!"air.render_target", i32 1, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"b"}
!5 = !{!6, !7, !8, !9, !10}
!6 = !{i32 0, !"air.fragment_input", !"generated(2uvDv2_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}
!7 = !{i32 1, !"air.fragment_input", !"generated(3linDv2_f)", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"lin"}
!8 = !{i32 2, !"air.fragment_input", !"generated(5whichj)", !"air.flat", !"air.arg_type_name", !"uint", !"air.arg_name", !"which"}
!9 = !{i32 3, !"air.fragment_input", !"generated(4tintDv3_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float3", !"air.arg_name", !"tint"}
!10 = !{i32 4, !"air.fragment_input", !"generated(4gonef)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float", !"air.arg_name", !"gone"}
