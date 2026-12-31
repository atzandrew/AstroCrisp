; vertex float4 place(uint i [[vertex_id]], constant float4 *at [[buffer(0)]]) { return at[i]; }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define <4 x float> @place(i32 %i, ptr addrspace(2) %at) {
  %n = zext i32 %i to i64
  %p = getelementptr inbounds <4 x float>, ptr addrspace(2) %at, i64 %n
  %v = load <4 x float>, ptr addrspace(2) %p, align 16
  ret <4 x float> %v
}
!air.version = !{!0}
!air.vertex = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @place, !2, !4}
!2 = !{!3}
!3 = !{!"air.position", !"air.arg_type_name", !"float4"}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
