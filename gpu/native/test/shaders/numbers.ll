; Numbers, one thread each: 'in' has what is calculated with, 'out' what came out. ../../../shader-check/cpu_tests.py has what is right, to the bit.
;   widen, narrow: bfloat to float and back.   bfloats: three bfloats in; what can be done with them
;   small: functions of AIR that are only a few instructions.   subnormals: x * 1 and x + 0 in float and in half
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @widen(ptr addrspace(1) %in, ptr addrspace(1) %out, i32 %i) {
  %i64 = zext i32 %i to i64
  %px = getelementptr inbounds bfloat, ptr addrspace(1) %in, i64 %i64
  %x = load bfloat, ptr addrspace(1) %px, align 2
  %y = fpext bfloat %x to float
  %q = getelementptr inbounds float, ptr addrspace(1) %out, i64 %i64
  store float %y, ptr addrspace(1) %q, align 4
  ret void
}

; the conversion is the last instruction before a phi. The load keeps LLVM from making a select of it
define void @narrow(ptr addrspace(1) %in, ptr addrspace(1) %out, i32 %i) {
  %i64 = zext i32 %i to i64
  %px = getelementptr inbounds float, ptr addrspace(1) %in, i64 %i64
  %more = icmp sge i32 %i, 0
  br i1 %more, label %some, label %end

end:
  %y = phi bfloat [ 0xR0000, %0 ], [ %n, %some ]
  %q = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %i64
  store bfloat %y, ptr addrspace(1) %q, align 2
  ret void

some:
  %x = load float, ptr addrspace(1) %px, align 4
  %n = fptrunc float %x to bfloat
  br label %end
}

define void @bfloats(ptr addrspace(1) %in, ptr addrspace(1) %out, i32 %i) {
  %i64 = zext i32 %i to i64
  %k = mul i64 %i64, 3
  %k1 = add i64 %k, 1
  %k2 = add i64 %k, 2
  %o = mul i64 %i64, 16
  %pa = getelementptr inbounds bfloat, ptr addrspace(1) %in, i64 %k
  %a = load bfloat, ptr addrspace(1) %pa, align 2
  %pb = getelementptr inbounds bfloat, ptr addrspace(1) %in, i64 %k1
  %b = load bfloat, ptr addrspace(1) %pb, align 2
  %pc = getelementptr inbounds bfloat, ptr addrspace(1) %in, i64 %k2
  %c = load bfloat, ptr addrspace(1) %pc, align 2
  %less = fcmp olt bfloat %a, %b
  %ih = bitcast bfloat %a to half
  %h = select i1 true, half %ih, half %ih
  %int0 = bitcast bfloat %b to i16
  %int = zext i16 %int0 to i32
  %r0 = fadd bfloat %a, %b
  %s0i = add i64 %o, 0
  %s0 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s0i
  store bfloat %r0, ptr addrspace(1) %s0, align 2
  %r1 = fsub bfloat %a, %b
  %s1i = add i64 %o, 1
  %s1 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s1i
  store bfloat %r1, ptr addrspace(1) %s1, align 2
  %r2 = fmul bfloat %a, %b
  %s2i = add i64 %o, 2
  %s2 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s2i
  store bfloat %r2, ptr addrspace(1) %s2, align 2
  %r3 = tail call bfloat @llvm.fmuladd.bf16(bfloat %a, bfloat %b, bfloat %c)
  %s3i = add i64 %o, 3
  %s3 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s3i
  store bfloat %r3, ptr addrspace(1) %s3, align 2
  %r4 = fneg bfloat %a
  %s4i = add i64 %o, 4
  %s4 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s4i
  store bfloat %r4, ptr addrspace(1) %s4, align 2
  %r5 = tail call bfloat @air.fabs.bf16(bfloat %a)
  %s5i = add i64 %o, 5
  %s5 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s5i
  store bfloat %r5, ptr addrspace(1) %s5, align 2
  %r6 = tail call bfloat @air.fmax.bf16(bfloat %a, bfloat %b)
  %s6i = add i64 %o, 6
  %s6 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s6i
  store bfloat %r6, ptr addrspace(1) %s6, align 2
  %r7 = select i1 %less, bfloat %a, bfloat 0xR3FC0
  %s7i = add i64 %o, 7
  %s7 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s7i
  store bfloat %r7, ptr addrspace(1) %s7, align 2
  %r8 = fmul bfloat %a, 0xR3FC0
  %s8i = add i64 %o, 8
  %s8 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s8i
  store bfloat %r8, ptr addrspace(1) %s8, align 2
  %hf = fpext half %h to float
  %r9 = fptrunc float %hf to bfloat
  %s9i = add i64 %o, 9
  %s9 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s9i
  store bfloat %r9, ptr addrspace(1) %s9, align 2
  %r10 = sitofp i32 %int to bfloat
  %s10i = add i64 %o, 10
  %s10 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s10i
  store bfloat %r10, ptr addrspace(1) %s10, align 2
  %r11 = tail call bfloat @air.convert.f.bf16.u.i32(i32 %int)
  %s11i = add i64 %o, 11
  %s11 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s11i
  store bfloat %r11, ptr addrspace(1) %s11, align 2
  %l16 = zext i1 %less to i16
  %s12i = add i64 %o, 12
  %s12 = getelementptr inbounds i16, ptr addrspace(1) %out, i64 %s12i
  store i16 %l16, ptr addrspace(1) %s12, align 2
  %ic = tail call i32 @air.convert.s.i32.f.bf16(bfloat %c)
  %ic16 = trunc i32 %ic to i16
  %s13i = add i64 %o, 13
  %s13 = getelementptr inbounds i16, ptr addrspace(1) %out, i64 %s13i
  store i16 %ic16, ptr addrspace(1) %s13, align 2
  %v0 = insertelement <2 x bfloat> undef, bfloat %a, i64 0
  %v1 = insertelement <2 x bfloat> %v0, bfloat %b, i64 1
  %v2 = fadd <2 x bfloat> %v1, <bfloat 0xR3F80, bfloat 0xRC000>
  %x0 = extractelement <2 x bfloat> %v2, i64 0
  %x1 = extractelement <2 x bfloat> %v2, i64 1
  %s14i = add i64 %o, 14
  %s14 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s14i
  store bfloat %x0, ptr addrspace(1) %s14, align 2
  %s15i = add i64 %o, 15
  %s15 = getelementptr inbounds bfloat, ptr addrspace(1) %out, i64 %s15i
  store bfloat %x1, ptr addrspace(1) %s15, align 2
  ret void
}
declare bfloat @llvm.fmuladd.bf16(bfloat, bfloat, bfloat)
declare bfloat @air.fabs.bf16(bfloat)
declare bfloat @air.fmax.bf16(bfloat, bfloat)
declare bfloat @air.convert.f.bf16.u.i32(i32)
declare i32 @air.convert.s.i32.f.bf16(bfloat)

define void @small(ptr addrspace(1) %in, ptr addrspace(1) %out, i32 %i) {
small.entry:
  %i64 = zext i32 %i to i64
  %k = mul i64 %i64, 3
  %k1 = add i64 %k, 1
  %k2 = add i64 %k, 2
  %o = mul i64 %i64, 16
  %pa = getelementptr inbounds i32, ptr addrspace(1) %in, i64 %k
  %a = load i32, ptr addrspace(1) %pa, align 4
  %pb = getelementptr inbounds i32, ptr addrspace(1) %in, i64 %k1
  %b = load i32, ptr addrspace(1) %pb, align 4
  %pc = getelementptr inbounds i32, ptr addrspace(1) %in, i64 %k2
  %c = load i32, ptr addrspace(1) %pc, align 4
  %a16 = trunc i32 %a to i16
  %a8 = trunc i32 %a to i8
  %b16 = trunc i32 %b to i16
  %b8 = trunc i32 %b to i8
  %c16 = trunc i32 %c to i16
  %c8 = trunc i32 %c to i8
  %r0 = tail call i32 @llvm.cttz.i32(i32 %a, i1 false)
  %s0i = add i64 %o, 0
  %s0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s0i
  store i32 %r0, ptr addrspace(1) %s0, align 4
  %r1 = tail call i16 @llvm.cttz.i16(i16 %a16, i1 false)
  %z1 = zext i16 %r1 to i32
  %s1i = add i64 %o, 1
  %s1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s1i
  store i32 %z1, ptr addrspace(1) %s1, align 4
  %r2 = tail call i8 @llvm.cttz.i8(i8 %a8, i1 false)
  %z2 = zext i8 %r2 to i32
  %s2i = add i64 %o, 2
  %s2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s2i
  store i32 %z2, ptr addrspace(1) %s2, align 4
  %r3 = tail call i32 @air.abs.u.i32(i32 %a)
  %s3i = add i64 %o, 3
  %s3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s3i
  store i32 %r3, ptr addrspace(1) %s3, align 4
  %r4 = tail call i32 @air.mad_sat.s.i32(i32 %a, i32 %b, i32 %c)
  %s4i = add i64 %o, 4
  %s4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s4i
  store i32 %r4, ptr addrspace(1) %s4, align 4
  %r5 = tail call i16 @air.mad_sat.s.i16(i16 %a16, i16 %b16, i16 %c16)
  %z5 = zext i16 %r5 to i32
  %s5i = add i64 %o, 5
  %s5 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s5i
  store i32 %z5, ptr addrspace(1) %s5, align 4
  %r6 = tail call i8 @air.mad_sat.s.i8(i8 %a8, i8 %b8, i8 %c8)
  %z6 = zext i8 %r6 to i32
  %s6i = add i64 %o, 6
  %s6 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s6i
  store i32 %z6, ptr addrspace(1) %s6, align 4
  %r7 = tail call i32 @air.mad_sat.u.i32(i32 %a, i32 %b, i32 %c)
  %s7i = add i64 %o, 7
  %s7 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s7i
  store i32 %r7, ptr addrspace(1) %s7, align 4
  %r8 = tail call i16 @air.mad_sat.u.i16(i16 %a16, i16 %b16, i16 %c16)
  %z8 = zext i16 %r8 to i32
  %s8i = add i64 %o, 8
  %s8 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s8i
  store i32 %z8, ptr addrspace(1) %s8, align 4
  %r9 = tail call i8 @air.mad_sat.u.i8(i8 %a8, i8 %b8, i8 %c8)
  %z9 = zext i8 %r9 to i32
  %s9i = add i64 %o, 9
  %s9 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s9i
  store i32 %z9, ptr addrspace(1) %s9, align 4
  %f = tail call <3 x float> @air.unpack.unorm.rg11b10f.v3f32(i32 %a)
  %f0 = extractelement <3 x float> %f, i64 0
  %s10i = add i64 %o, 10
  %s10 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %s10i
  store float %f0, ptr addrspace(1) %s10, align 4
  %f1 = extractelement <3 x float> %f, i64 1
  %s11i = add i64 %o, 11
  %s11 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %s11i
  store float %f1, ptr addrspace(1) %s11, align 4
  %f2 = extractelement <3 x float> %f, i64 2
  %s12i = add i64 %o, 12
  %s12 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %s12i
  store float %f2, ptr addrspace(1) %s12, align 4
  %two = lshr i32 %b, 5
  %w = trunc i32 %two to i2
  switch i2 %w, label %other [
    i2 1, label %one
    i2 -1, label %three
  ]
one:
  br label %other
three:
  br label %other
other:
  %r13 = phi i32 [ 70, %small.entry ], [ 71, %one ], [ 73, %three ]
  %s13i = add i64 %o, 13
  %s13 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s13i
  store i32 %r13, ptr addrspace(1) %s13, align 4
  ret void
}
declare i32 @llvm.cttz.i32(i32, i1)
declare i16 @llvm.cttz.i16(i16, i1)
declare i8 @llvm.cttz.i8(i8, i1)
declare i32 @air.abs.u.i32(i32)
declare i32 @air.mad_sat.s.i32(i32, i32, i32)
declare i16 @air.mad_sat.s.i16(i16, i16, i16)
declare i8 @air.mad_sat.s.i8(i8, i8, i8)
declare i32 @air.mad_sat.u.i32(i32, i32, i32)
declare i16 @air.mad_sat.u.i16(i16, i16, i16)
declare i8 @air.mad_sat.u.i8(i8, i8, i8)
declare <3 x float> @air.unpack.unorm.rg11b10f.v3f32(i32)

define void @subnormals(ptr addrspace(1) %in, ptr addrspace(1) %out, i32 %i) {
  %i64 = zext i32 %i to i64
  %o = mul i64 %i64, 4
  %px = getelementptr inbounds float, ptr addrspace(1) %in, i64 %i64
  %x = load float, ptr addrspace(1) %px, align 4
  %one = fmul float %x, 1.000000e+00
  %two = fadd float %x, 0.000000e+00
  %s0i = add i64 %o, 0
  %s0 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %s0i
  store float %one, ptr addrspace(1) %s0, align 4
  %s1i = add i64 %o, 1
  %s1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %s1i
  store float %two, ptr addrspace(1) %s1, align 4
  %bits = bitcast float %x to i32
  %low = lshr i32 %bits, 13
  %b16 = trunc i32 %low to i16
  %h = bitcast i16 %b16 to half
  %h1 = fmul half %h, 1.000000e+00
  %h2 = fadd half %h, 0.000000e+00
  %c2 = bitcast half %h1 to i16
  %d2 = zext i16 %c2 to i32
  %s2i = add i64 %o, 2
  %s2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s2i
  store i32 %d2, ptr addrspace(1) %s2, align 4
  %c3 = bitcast half %h2 to i16
  %d3 = zext i16 %c3 to i32
  %s3i = add i64 %o, 3
  %s3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %s3i
  store i32 %d3, ptr addrspace(1) %s3, align 4
  ret void
}
!air.version = !{!0}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{}
!air.kernel = !{!10, !11, !12, !13, !14}
!10 = !{ptr @widen, !1, !2}
!11 = !{ptr @narrow, !1, !2}
!12 = !{ptr @bfloats, !1, !2}
!13 = !{ptr @small, !1, !2}
!14 = !{ptr @subnormals, !1, !2}
!2 = !{!3, !4, !5}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"in"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!5 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
