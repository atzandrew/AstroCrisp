; [[visible]] uint shape(uint); struct In { float2 at [[attribute(1)]]; };
; kernel void linked(In in [[stage_in]], device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]]) { out[i] = shape(i) + uint(in.at.x); }
; The function comes from the pipeline's linked functions, the input from a buffer that its stage input descriptor names.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

declare i32 @"shape.MTL_VISIBLE_FN_REF"(i32) section "air.externally_defined"
define void @linked(<2 x float> %at, ptr addrspace(1) %out, i32 %i) {
  %a = call i32 @"shape.MTL_VISIBLE_FN_REF"(i32 %i)
  %x = extractelement <2 x float> %at, i32 0
  %u = fptoui float %x to i32
  %s = add i32 %a, %u
  %k = zext i32 %i to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %k
  store i32 %s, ptr addrspace(1) %p, align 4
  ret void
}
!air.version = !{!0}
!air.kernel = !{!1}
!air.visible_function_references = !{!6}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @linked, !2, !3}
!2 = !{}
!3 = !{!4, !5, !7}
!4 = !{i32 0, !"air.stage_in", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"float2", !"air.arg_name", !"at"}
!5 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{!"air.visible_function_reference", ptr @"shape.MTL_VISIBLE_FN_REF", !"shape"}
!7 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
