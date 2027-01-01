; struct Vertex { float4 at; float2 uv; uint turns, pad; }; struct Out { float4 at [[position]]; float2 uv; };
; vertex Out slow_corner(uint i [[vertex_id]], uint n [[instance_id]], constant Vertex *v [[buffer(0)]], uint i0 [[base_vertex]], uint n0 [[base_instance]])
; { return {i < i0 || n < n0 ? 2 : v[4 * n + i].at, v[4 * n + i].uv}; }
; It turns in a loop v[4 * n + i].turns times first, for native_long.c. What comes out is 0 about once in 2^32 times.
; In Metal the numbers of vertex and instance contain the first ones. If they don't, nothing is drawn.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define { <4 x float>, <2 x float> } @slow_corner(i32 %i, i32 %n, ptr addrspace(2) %v, i32 %i0, i32 %n0) {
entry:
  %n4 = shl i32 %n, 2
  %k = add i32 %n4, %i
  %k64 = zext i32 %k to i64
  %p = getelementptr inbounds [32 x i8], ptr addrspace(2) %v, i64 %k64
  %at = load <4 x float>, ptr addrspace(2) %p, align 16
  %q = getelementptr inbounds i8, ptr addrspace(2) %p, i64 16
  %uv = load <2 x float>, ptr addrspace(2) %q, align 8
  %pc = getelementptr inbounds i8, ptr addrspace(2) %p, i64 24
  %turns = load i32, ptr addrspace(2) %pc, align 8
  %seed = add i32 %k, 1
  br label %turn
turn:
  %left = phi i32 [ %turns, %entry ], [ %less, %turn ]
  %h = phi i32 [ %seed, %entry ], [ %next, %turn ]
  %m = mul i32 %h, 1664525
  %next = add i32 %m, 1013904223
  %less = add i32 %left, -1
  %more = icmp ugt i32 %left, 1
  br i1 %more, label %turn, label %done
done:
  %never = icmp eq i32 %next, 0
  %x = icmp ult i32 %i, %i0
  %y = icmp ult i32 %n, %n0
  %z0 = or i1 %x, %y
  %z = or i1 %z0, %never
  %to = select i1 %z, <4 x float> <float 2.0, float 2.0, float 2.0, float 1.0>, <4 x float> %at
  %a = insertvalue { <4 x float>, <2 x float> } undef, <4 x float> %to, 0
  %b = insertvalue { <4 x float>, <2 x float> } %a, <2 x float> %uv, 1
  ret { <4 x float>, <2 x float> } %b
}
!air.version = !{!0}
!air.vertex = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @slow_corner, !2, !5}
!2 = !{!3, !4}
!3 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!4 = !{!"air.vertex_output", !"generated(2uvDv2_f)", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}
!5 = !{!6, !7, !8, !9, !10}
!6 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!7 = !{i32 1, !"air.instance_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"n"}
!8 = !{i32 2, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 32, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"Vertex", !"air.arg_name", !"v"}
!9 = !{i32 3, !"air.base_vertex", !"air.arg_type_name", !"uint", !"air.arg_name", !"i0"}
!10 = !{i32 4, !"air.base_instance", !"air.arg_type_name", !"uint", !"air.arg_name", !"n0"}
