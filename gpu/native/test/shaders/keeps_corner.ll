; struct Out { float4 at [[position]]; float2 uv; };
; vertex Out keeps_corner(uint i [[vertex_id]], constant float4 *v [[buffer(0)]], device atomic_uint *n [[buffer(1)]], device uint *seen [[buffer(2)]])
; { seen[i] = i + 1000; atomic_fetch_add_explicit(n, 1, memory_order_relaxed); return {v[i], v[i].xy}; }
; A vertex function that stores: it has to do so once for a vertex, though the GPU runs it a second time for 'uv'
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

declare i32 @air.atomic.global.add.u.i32(ptr addrspace(1), i32, i32, i32, i1)
define { <4 x float>, <2 x float> } @keeps_corner(i32 %i, ptr addrspace(2) %v, ptr addrspace(1) %n, ptr addrspace(1) %seen) {
  %k = zext i32 %i to i64
  %s = getelementptr inbounds i32, ptr addrspace(1) %seen, i64 %k
  %t = add i32 %i, 1000
  store i32 %t, ptr addrspace(1) %s, align 4
  %old = tail call i32 @air.atomic.global.add.u.i32(ptr addrspace(1) %n, i32 1, i32 0, i32 2, i1 true)
  %p = getelementptr inbounds <4 x float>, ptr addrspace(2) %v, i64 %k
  %at = load <4 x float>, ptr addrspace(2) %p, align 16
  %uv = shufflevector <4 x float> %at, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %a = insertvalue { <4 x float>, <2 x float> } undef, <4 x float> %at, 0
  %b = insertvalue { <4 x float>, <2 x float> } %a, <2 x float> %uv, 1
  ret { <4 x float>, <2 x float> } %b
}
!air.version = !{!0}
!air.vertex = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @keeps_corner, !2, !5}
!2 = !{!3, !4}
!3 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!4 = !{!"air.vertex_output", !"generated(2uvDv2_f)", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}
!5 = !{!6, !7, !8, !9}
!6 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!7 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"v"}
!8 = !{i32 2, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"atomic_uint", !"air.arg_name", !"n"}
!9 = !{i32 3, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"seen"}
