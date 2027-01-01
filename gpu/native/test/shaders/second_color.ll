; SPDX-License-Identifier: MIT
; Fragment functions with two colours for one target, in different types. index_two and other_target are none that Metal allows.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"
define { <4 x float>, <4 x half> } @float_half() {
  ret { <4 x float>, <4 x half> } { <4 x float> <float 0.5, float 0.25, float 0.125, float 0.75>, <4 x half> <half 0.25, half 0.5, half 1.0, half 0.5> }
}
define { <4 x half>, <4 x float> } @half_float() {
  ret { <4 x half>, <4 x float> } { <4 x half> <half 0.5, half 0.25, half 0.125, half 0.75>, <4 x float> <float 0.25, float 0.5, float 1.0, float 0.5> }
}
define { <4 x float>, <3 x half> } @float_three() {
  ret { <4 x float>, <3 x half> } { <4 x float> <float 0.5, float 0.25, float 0.125, float 0.75>, <3 x half> <half 0.25, half 0.5, half 1.0> }
}
define { <4 x half>, <4 x half> } @second_first() {
  ret { <4 x half>, <4 x half> } { <4 x half> <half 0.25, half 0.5, half 1.0, half 0.5>, <4 x half> <half 0.5, half 0.25, half 0.125, half 0.75> }
}
define { <4 x float>, <4 x float> } @index_two() {
  ret { <4 x float>, <4 x float> } { <4 x float> <float 0.5, float 0.25, float 0.125, float 0.75>, <4 x float> <float 0.25, float 0.5, float 1.0, float 0.5> }
}
define { <4 x float>, <4 x float> } @other_target() {
  ret { <4 x float>, <4 x float> } { <4 x float> <float 0.5, float 0.25, float 0.125, float 0.75>, <4 x float> <float 0.25, float 0.5, float 1.0, float 0.5> }
}
define { <4 x float>, <4 x half> } @two_ways(<4 x float> %place) {
  %x = extractelement <4 x float> %place, i64 0
  %right = fsub float %x, 8.0
  %left = fcmp olt float %x, 8.0
  br i1 %left, label %a, label %b
a:
  %a0 = insertelement <4 x float> poison, float %x, i64 0
  %a1 = shufflevector <4 x float> %a0, <4 x float> poison, <4 x i32> zeroinitializer
  %a2 = fmul <4 x float> %a1, <float 0.5, float 0.25, float 0.125, float 0.75>
  %a3 = fmul <4 x float> %a1, <float 0.25, float 0.5, float 1.0, float 0.5>
  %a4 = fptrunc <4 x float> %a3 to <4 x half>
  %a5 = insertvalue { <4 x float>, <4 x half> } poison, <4 x float> %a2, 0
  %a6 = insertvalue { <4 x float>, <4 x half> } %a5, <4 x half> %a4, 1
  ret { <4 x float>, <4 x half> } %a6
b:
  %b0 = insertelement <4 x float> poison, float %right, i64 0
  %b1 = shufflevector <4 x float> %b0, <4 x float> poison, <4 x i32> zeroinitializer
  %b2 = fmul <4 x float> %b1, <float 1.0, float 1.0, float 1.0, float 1.0>
  %b3 = fmul <4 x float> %b1, <float 0.125, float 0.125, float 0.125, float 0.125>
  %b4 = fptrunc <4 x float> %b3 to <4 x half>
  %b5 = insertvalue { <4 x float>, <4 x half> } poison, <4 x float> %b2, 0
  %b6 = insertvalue { <4 x float>, <4 x half> } %b5, <4 x half> %b4, 1
  ret { <4 x float>, <4 x half> } %b6
}
!air.version = !{!0}
!air.fragment = !{!10, !14, !18, !22, !26, !30, !34}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{}
!10 = !{ptr @float_half, !11, !1}
!11 = !{!12, !13}
!12 = !{!"air.render_target", i32 0, i32 0}
!13 = !{!"air.render_target", i32 0, i32 1}
!14 = !{ptr @half_float, !15, !1}
!15 = !{!16, !17}
!16 = !{!"air.render_target", i32 0, i32 0}
!17 = !{!"air.render_target", i32 0, i32 1}
!18 = !{ptr @float_three, !19, !1}
!19 = !{!20, !21}
!20 = !{!"air.render_target", i32 0, i32 0}
!21 = !{!"air.render_target", i32 0, i32 1}
!22 = !{ptr @second_first, !23, !1}
!23 = !{!24, !25}
!24 = !{!"air.render_target", i32 0, i32 1}
!25 = !{!"air.render_target", i32 0, i32 0}
!26 = !{ptr @index_two, !27, !1}
!27 = !{!28, !29}
!28 = !{!"air.render_target", i32 0, i32 0}
!29 = !{!"air.render_target", i32 0, i32 2}
!30 = !{ptr @other_target, !31, !1}
!31 = !{!32, !33}
!32 = !{!"air.render_target", i32 0, i32 0}
!33 = !{!"air.render_target", i32 1, i32 1}
!34 = !{ptr @two_ways, !35, !38}
!35 = !{!36, !37}
!36 = !{!"air.render_target", i32 0, i32 0}
!37 = !{!"air.render_target", i32 0, i32 1}
!38 = !{!39}
!39 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"place"}
