; struct Args { uint count, instances; device uint *job; };
; kernel void arrange(constant Args &args [[buffer(0)]]) { args.job[11] = args.count; args.job[12] = args.instances; }
; A draw with arguments that the GPU makes: this writes them into the draw's job, which waits.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @arrange(ptr addrspace(2) %args) {
  %n = load i32, ptr addrspace(2) %args, align 8
  %pi = getelementptr inbounds i8, ptr addrspace(2) %args, i64 4
  %i = load i32, ptr addrspace(2) %pi, align 4
  %pj = getelementptr inbounds i8, ptr addrspace(2) %args, i64 8
  %job = load ptr addrspace(1), ptr addrspace(2) %pj, align 8
  %a = getelementptr inbounds i32, ptr addrspace(1) %job, i64 11
  %b = getelementptr inbounds i32, ptr addrspace(1) %job, i64 12
  store i32 %n, ptr addrspace(1) %a, align 4
  store i32 %i, ptr addrspace(1) %b, align 4
  ret void
}
!air.version = !{!0}
!air.kernel = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @arrange, !2, !3}
!2 = !{}
!3 = !{!4}
!4 = !{i32 0, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"Args", !"air.arg_name", !"args"}
