; struct In { float4 at [[attribute(0)]]; float2 corner [[attribute(1)]]; float2 shift [[attribute(2)]]; float4 tint [[attribute(4)]]; };
; struct Out { float4 p [[position]]; float2 uv; float2 lin [[center_no_perspective]]; uint which [[flat]]; float4 unread; float3 tint; };
; vertex Out spread(In v [[stage_in]], uint i [[vertex_id]]) { return {v.at + float4(v.shift * v.at.w, 0, 0), v.corner, v.corner, i, v.tint, v.tint.xyz}; }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define { <4 x float>, <2 x float>, <2 x float>, i32, <4 x float>, <3 x float> } @spread(<4 x float> %at, <2 x float> %corner, <2 x float> %shift, <4 x float> %tint, i32 %i) {
  %w = shufflevector <4 x float> %at, <4 x float> poison, <2 x i32> <i32 3, i32 3>
  %s = fmul <2 x float> %shift, %w
  %s4 = shufflevector <2 x float> %s, <2 x float> zeroinitializer, <4 x i32> <i32 0, i32 1, i32 2, i32 3>
  %p = fadd <4 x float> %at, %s4
  %t3 = shufflevector <4 x float> %tint, <4 x float> poison, <3 x i32> <i32 0, i32 1, i32 2>
  %r0 = insertvalue { <4 x float>, <2 x float>, <2 x float>, i32, <4 x float>, <3 x float> } undef, <4 x float> %p, 0
  %r1 = insertvalue { <4 x float>, <2 x float>, <2 x float>, i32, <4 x float>, <3 x float> } %r0, <2 x float> %corner, 1
  %r2 = insertvalue { <4 x float>, <2 x float>, <2 x float>, i32, <4 x float>, <3 x float> } %r1, <2 x float> %corner, 2
  %r3 = insertvalue { <4 x float>, <2 x float>, <2 x float>, i32, <4 x float>, <3 x float> } %r2, i32 %i, 3
  %r4 = insertvalue { <4 x float>, <2 x float>, <2 x float>, i32, <4 x float>, <3 x float> } %r3, <4 x float> %tint, 4
  %r5 = insertvalue { <4 x float>, <2 x float>, <2 x float>, i32, <4 x float>, <3 x float> } %r4, <3 x float> %t3, 5
  ret { <4 x float>, <2 x float>, <2 x float>, i32, <4 x float>, <3 x float> } %r5
}
!air.version = !{!0}
!air.vertex = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @spread, !2, !9}
!2 = !{!3, !4, !5, !6, !7, !8}
!3 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"p"}
!4 = !{!"air.vertex_output", !"generated(2uvDv2_f)", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}
!5 = !{!"air.vertex_output", !"generated(3linDv2_f)", !"air.arg_type_name", !"float2", !"air.arg_name", !"lin"}
!6 = !{!"air.vertex_output", !"generated(5whichj)", !"air.arg_type_name", !"uint", !"air.arg_name", !"which"}
!7 = !{!"air.vertex_output", !"generated(6unreadDv4_f)", !"air.arg_type_name", !"float4", !"air.arg_name", !"unread"}
!8 = !{!"air.vertex_output", !"generated(4tintDv3_f)", !"air.arg_type_name", !"float3", !"air.arg_name", !"tint"}
!9 = !{!10, !11, !12, !13, !14}
!10 = !{i32 0, !"air.vertex_input", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!11 = !{i32 1, !"air.vertex_input", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"float2", !"air.arg_name", !"corner"}
!12 = !{i32 2, !"air.vertex_input", !"air.location_index", i32 2, i32 1, !"air.arg_type_name", !"float2", !"air.arg_name", !"shift"}
!13 = !{i32 3, !"air.vertex_input", !"air.location_index", i32 4, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"tint"}
!14 = !{i32 4, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
