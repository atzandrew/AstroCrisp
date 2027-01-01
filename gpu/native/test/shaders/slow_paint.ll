; struct Args { float4 color; uint turns; };
; fragment float4 slow_paint(float2 uv, constant Args &args [[buffer(0)]]) { turns in a loop args.turns times, for native_long.c; return args.color; }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define <4 x float> @slow_paint(<2 x float> %uv, ptr addrspace(2) %args) {
entry:
  %color = load <4 x float>, ptr addrspace(2) %args, align 16
  %pc = getelementptr inbounds i8, ptr addrspace(2) %args, i64 16
  %turns = load i32, ptr addrspace(2) %pc, align 16
  %u = extractelement <2 x float> %uv, i32 0
  %seed = bitcast float %u to i32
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
  %r = select i1 %never, <4 x float> <float 1.0, float 1.0, float 1.0, float 1.0>, <4 x float> %color
  ret <4 x float> %r
}
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @slow_paint, !2, !4}
!2 = !{!3}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.fragment_input", !"generated(2uvDv2_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}
!6 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 32, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 32, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"Args", !"air.arg_name", !"args"}
