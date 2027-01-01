; [[visible]] uint shape(uint i) { return i * 3 + 1; }
; For linked.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define i32 @shape(i32 %i) {
  %a = mul i32 %i, 3
  %b = add i32 %a, 1
  ret i32 %b
}
!air.version = !{!0}
!air.visible = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @shape, !2, !3}
!2 = !{}
!3 = !{!4}
!4 = !{i32 0, !"air.function_input", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
