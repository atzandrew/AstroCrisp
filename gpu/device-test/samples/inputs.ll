; kernel void inputs(float4 a [[stage_in, attribute(0)]], int4 b [[attribute(1)]], uint4 c [[attribute(2)]], uint i [[thread_position_in_grid]], device float4 *out [[buffer(0)]])
; { out[3 * i] = a; out[3 * i + 1] = as_type<float4>(b); out[3 * i + 2] = as_type<float4>(c); }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @inputs(<4 x float> %a, <4 x i32> %b, <4 x i32> %c, i32 %i, ptr addrspace(1) %out) {
  %n = mul i32 %i, 3
  %n0 = zext i32 %n to i64
  %n1 = add i64 %n0, 1
  %n2 = add i64 %n0, 2
  %bf = bitcast <4 x i32> %b to <4 x float>
  %cf = bitcast <4 x i32> %c to <4 x float>
  %p0 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 %n0
  store <4 x float> %a, ptr addrspace(1) %p0, align 16
  %p1 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 %n1
  store <4 x float> %bf, ptr addrspace(1) %p1, align 16
  %p2 = getelementptr inbounds <4 x float>, ptr addrspace(1) %out, i64 %n2
  store <4 x float> %cf, ptr addrspace(1) %p2, align 16
  ret void
}
!air.version = !{!0}
!air.kernel = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @inputs, !2, !3}
!2 = !{}
!3 = !{!4, !5, !6, !7, !8}
!4 = !{i32 0, !"air.stage_in", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a"}
!5 = !{i32 1, !"air.stage_in", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"int4", !"air.arg_name", !"b"}
!6 = !{i32 2, !"air.stage_in", !"air.location_index", i32 2, i32 1, !"air.arg_type_name", !"uint4", !"air.arg_name", !"c"}
!7 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!8 = !{i32 4, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"out"}
