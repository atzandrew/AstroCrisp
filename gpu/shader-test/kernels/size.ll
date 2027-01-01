; What a kernel is told about the size of its group. The last group of a row, a column or a layer can be smaller than the others.
; kernel void size(device uint2 *out [[buffer(0)]], uint3 p [[thread_position_in_grid]], uint3 grid [[threads_per_grid]],
;                  uint3 here [[threads_per_threadgroup]], uint3 asked [[dispatch_threads_per_threadgroup]])
; { out[(p.z * grid.y + p.y) * grid.x + p.x] = uint2(here.x | here.y << 11 | here.z << 22, asked.x | asked.y << 11 | asked.z << 22); }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @size(ptr addrspace(1) %out, <3 x i32> %p, <3 x i32> %grid, <3 x i32> %here, <3 x i32> %asked) {
  %px = extractelement <3 x i32> %p, i64 0
  %py = extractelement <3 x i32> %p, i64 1
  %pz = extractelement <3 x i32> %p, i64 2
  %gx = extractelement <3 x i32> %grid, i64 0
  %gy = extractelement <3 x i32> %grid, i64 1
  %a = mul i32 %pz, %gy
  %b = add i32 %a, %py
  %c = mul i32 %b, %gx
  %n = add i32 %c, %px
  %n64 = zext i32 %n to i64
  %to = getelementptr inbounds <2 x i32>, ptr addrspace(1) %out, i64 %n64
  %hx = extractelement <3 x i32> %here, i64 0
  %hy = extractelement <3 x i32> %here, i64 1
  %hz = extractelement <3 x i32> %here, i64 2
  %hy1 = shl i32 %hy, 11
  %hz1 = shl i32 %hz, 22
  %h1 = or i32 %hx, %hy1
  %h2 = or i32 %h1, %hz1
  %ax = extractelement <3 x i32> %asked, i64 0
  %ay = extractelement <3 x i32> %asked, i64 1
  %az = extractelement <3 x i32> %asked, i64 2
  %ay1 = shl i32 %ay, 11
  %az1 = shl i32 %az, 22
  %a1 = or i32 %ax, %ay1
  %a2 = or i32 %a1, %az1
  %v0 = insertelement <2 x i32> undef, i32 %h2, i64 0
  %v1 = insertelement <2 x i32> %v0, i32 %a2, i64 1
  store <2 x i32> %v1, ptr addrspace(1) %to, align 8
  ret void
}
!air.version = !{!0}
!air.kernel = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @size, !2, !3}
!2 = !{}
!3 = !{!4, !5, !6, !7, !8}
!4 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"uint2", !"air.arg_name", !"out"}
!5 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"p"}
!6 = !{i32 2, !"air.threads_per_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"grid"}
!7 = !{i32 3, !"air.threads_per_threadgroup", !"air.arg_type_name", !"uint3", !"air.arg_name", !"here"}
!8 = !{i32 4, !"air.dispatch_threads_per_threadgroup", !"air.arg_type_name", !"uint3", !"air.arg_name", !"asked"}
