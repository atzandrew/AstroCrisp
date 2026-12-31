; fragment void take(float4 at [[position]], float4 c [[color(0)]], texture2d<float, access::write> t [[texture(0)]]) { t.write(c, uint2(at.xy)); }
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @take(<4 x float> %at, <4 x float> %c, ptr addrspace(1) %t) {
  %xy = shufflevector <4 x float> %at, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %p = tail call <2 x i32> @air.convert.u.v2i32.f.v2f32(<2 x float> %xy)
  tail call void @air.write_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> %p, <4 x float> %c, i32 0, i32 2)
  ret void
}
declare <2 x i32> @air.convert.u.v2i32.f.v2f32(<2 x float>)
declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32, i32)
!air.version = !{!0}
!air.fragment = !{!1}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @take, !2, !4}
!2 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!6 = !{i32 1, !"air.render_target", i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"c"}
!7 = !{i32 2, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"t"}
