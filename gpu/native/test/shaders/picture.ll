; struct Inner { texture2d<float> t; sampler s; }; struct Args { constant Inner *inner; float4 tint; };
; fragment float4 picture(float2 uv, constant Args &args [[buffer(0)]]) { return args.inner->t.sample(args.inner->s, uv) * args.tint; }
; The GPU reads the texture and its sampler from an argument buffer that another one points to.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define <4 x float> @picture(<2 x float> %uv, ptr addrspace(2) %args) {
  %inner = load ptr addrspace(2), ptr addrspace(2) %args, align 8
  %t = load ptr addrspace(1), ptr addrspace(2) %inner, align 8
  %ps = getelementptr inbounds i8, ptr addrspace(2) %inner, i64 8
  %s = load ptr addrspace(2), ptr addrspace(2) %ps, align 8
  %pt = getelementptr inbounds i8, ptr addrspace(2) %args, i64 16
  %tint = load <4 x float>, ptr addrspace(2) %pt, align 16
  %r = tail call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) %s, <2 x float> %uv, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v = extractvalue { <4 x float>, i8 } %r, 0
  %c = fmul <4 x float> %v, %tint
  ret <4 x float> %c
}
declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @picture, !2, !4}
!2 = !{!3}
!3 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.fragment_input", !"generated(2uvDv2_f)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}
!6 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 32, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 32, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"Args", !"air.arg_name", !"args"}
