; Threads that end before a barrier. They no longer count there: those that are left meet at it alone.
; kernel void leave(device uint *out [[buffer(0)]], constant uint &stay [[buffer(1)]], threadgroup uint *sum [[threadgroup(0)]],
;                   uint i [[thread_index_in_threadgroup]], uint3 g [[threadgroup_position_in_grid]])
; { device uint *p = out + g.x * 256;  p[i] = 1;  if (i >= stay) return;
;   sum[i] = g.x * 256 + i + 1;  threadgroup_barrier(mem_threadgroup);  p[i] = 2 + sum[i & 56];
;   threadgroup_barrier(mem_threadgroup);  if (i == 0) p[255] = 77; }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @leave(ptr addrspace(1) %out, ptr addrspace(2) %ps, ptr addrspace(3) %sum, i32 %i, <3 x i32> %g) {
  %gx = extractelement <3 x i32> %g, i64 0
  %base = shl i32 %gx, 8
  %k = add i32 %base, %i
  %k64 = zext i32 %k to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %k64
  store i32 1, ptr addrspace(1) %p, align 4
  %stay = load i32, ptr addrspace(2) %ps, align 4
  %gone = icmp uge i32 %i, %stay
  br i1 %gone, label %end, label %on
on:
  %i64 = zext i32 %i to i64
  %mine = getelementptr inbounds i32, ptr addrspace(3) %sum, i64 %i64
  %i1 = add i32 %k, 1
  store i32 %i1, ptr addrspace(3) %mine, align 4
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %next = and i32 %i, 56
  %n64 = zext i32 %next to i64
  %other = getelementptr inbounds i32, ptr addrspace(3) %sum, i64 %n64
  %v = load i32, ptr addrspace(3) %other, align 4
  %v2 = add i32 %v, 2
  store i32 %v2, ptr addrspace(1) %p, align 4
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %first = icmp eq i32 %i, 0
  br i1 %first, label %last, label %end
last:
  %l = add i32 %base, 255
  %l64 = zext i32 %l to i64
  %pl = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %l64
  store i32 77, ptr addrspace(1) %pl, align 4
  br label %end
end:
  ret void
}
declare void @air.wg.barrier(i32, i32, i32)
!air.version = !{!0}
!air.kernel = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @leave, !2, !3}
!2 = !{}
!3 = !{!4, !5, !6, !7, !8}
!4 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!5 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"stay"}
!6 = !{i32 2, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 3, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"sum"}
!7 = !{i32 3, !"air.thread_index_in_threadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!8 = !{i32 4, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"g"}
