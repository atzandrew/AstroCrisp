; struct Args { uint turns; device uint *out; };
; kernel void slow_add(constant Args &args [[buffer(0)]], uint i [[thread_position_in_grid]]) { h = i + 1; args.turns times: h = h * 1664525 + 1013904223; args.out[i] += h; }
; It adds, so that a thread that runs twice shows. For native_long.c
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @slow_add(ptr addrspace(2) %args, i32 %i) {
entry:
  %turns = load i32, ptr addrspace(2) %args, align 8
  %pp = getelementptr inbounds i8, ptr addrspace(2) %args, i64 8
  %out = load ptr addrspace(1), ptr addrspace(2) %pp, align 8
  %seed = add i32 %i, 1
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
  %i64 = zext i32 %i to i64
  %at = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %i64
  %old = load i32, ptr addrspace(1) %at, align 4
  %new = add i32 %old, %next
  store i32 %new, ptr addrspace(1) %at, align 4
  ret void
}
!air.version = !{!0}
!air.kernel = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @slow_add, !2, !3}
!2 = !{}
!3 = !{!4, !5}
!4 = !{i32 0, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"Args", !"air.arg_name", !"args"}
!5 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
