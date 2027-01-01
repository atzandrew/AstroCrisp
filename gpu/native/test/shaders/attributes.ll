; SPDX-License-Identifier: MIT
; The 31 attributes that Metal has. many: each goes to an output of its own (i % 8: float4, half3, int, ushort2, uchar4, float, uint2, short).   last: only number 30
; beyond: number 31, which there is not.   many_inputs: a kernel with 31 stage inputs, out[i] = input i.   last_input, input_beyond: as the two above
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"
define { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } @many(<4 x float> %a0, <3 x half> %a1, i32 %a2, <2 x i16> %a3, <4 x i8> %a4, float %a5, <2 x i32> %a6, i16 %a7, <4 x float> %a8, <3 x half> %a9, i32 %a10, <2 x i16> %a11, <4 x i8> %a12, float %a13, <2 x i32> %a14, i16 %a15, <4 x float> %a16, <3 x half> %a17, i32 %a18, <2 x i16> %a19, <4 x i8> %a20, float %a21, <2 x i32> %a22, i16 %a23, <4 x float> %a24, <3 x half> %a25, i32 %a26, <2 x i16> %a27, <4 x i8> %a28, float %a29, <2 x i32> %a30) {
  %r0 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } poison, <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, 0
  %r1 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r0, <4 x float> %a0, 1
  %r2 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r1, <3 x half> %a1, 2
  %r3 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r2, i32 %a2, 3
  %r4 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r3, <2 x i16> %a3, 4
  %r5 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r4, <4 x i8> %a4, 5
  %r6 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r5, float %a5, 6
  %r7 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r6, <2 x i32> %a6, 7
  %r8 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r7, i16 %a7, 8
  %r9 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r8, <4 x float> %a8, 9
  %r10 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r9, <3 x half> %a9, 10
  %r11 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r10, i32 %a10, 11
  %r12 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r11, <2 x i16> %a11, 12
  %r13 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r12, <4 x i8> %a12, 13
  %r14 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r13, float %a13, 14
  %r15 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r14, <2 x i32> %a14, 15
  %r16 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r15, i16 %a15, 16
  %r17 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r16, <4 x float> %a16, 17
  %r18 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r17, <3 x half> %a17, 18
  %r19 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r18, i32 %a18, 19
  %r20 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r19, <2 x i16> %a19, 20
  %r21 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r20, <4 x i8> %a20, 21
  %r22 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r21, float %a21, 22
  %r23 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r22, <2 x i32> %a22, 23
  %r24 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r23, i16 %a23, 24
  %r25 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r24, <4 x float> %a24, 25
  %r26 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r25, <3 x half> %a25, 26
  %r27 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r26, i32 %a26, 27
  %r28 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r27, <2 x i16> %a27, 28
  %r29 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r28, <4 x i8> %a28, 29
  %r30 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r29, float %a29, 30
  %r31 = insertvalue { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r30, <2 x i32> %a30, 31
  ret { <4 x float>, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32>, i16, <4 x float>, <3 x half>, i32, <2 x i16>, <4 x i8>, float, <2 x i32> } %r31
}
define { <4 x float>, <2 x i32> } @last(<2 x i32> %a30) {
  %r0 = insertvalue { <4 x float>, <2 x i32> } poison, <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, 0
  %r1 = insertvalue { <4 x float>, <2 x i32> } %r0, <2 x i32> %a30, 1
  ret { <4 x float>, <2 x i32> } %r1
}
define { <4 x float>, i16 } @beyond(i16 %a31) {
  %r0 = insertvalue { <4 x float>, i16 } poison, <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, 0
  %r1 = insertvalue { <4 x float>, i16 } %r0, i16 %a31, 1
  ret { <4 x float>, i16 } %r1
}
define void @many_inputs(i32 %a0, i32 %a1, i32 %a2, i32 %a3, i32 %a4, i32 %a5, i32 %a6, i32 %a7, i32 %a8, i32 %a9, i32 %a10, i32 %a11, i32 %a12, i32 %a13, i32 %a14, i32 %a15, i32 %a16, i32 %a17, i32 %a18, i32 %a19, i32 %a20, i32 %a21, i32 %a22, i32 %a23, i32 %a24, i32 %a25, i32 %a26, i32 %a27, i32 %a28, i32 %a29, i32 %a30, ptr addrspace(1) %out) {
  %p0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 0
  store i32 %a0, ptr addrspace(1) %p0, align 4
  %p1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 1
  store i32 %a1, ptr addrspace(1) %p1, align 4
  %p2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 2
  store i32 %a2, ptr addrspace(1) %p2, align 4
  %p3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 3
  store i32 %a3, ptr addrspace(1) %p3, align 4
  %p4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 4
  store i32 %a4, ptr addrspace(1) %p4, align 4
  %p5 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 5
  store i32 %a5, ptr addrspace(1) %p5, align 4
  %p6 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 6
  store i32 %a6, ptr addrspace(1) %p6, align 4
  %p7 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 7
  store i32 %a7, ptr addrspace(1) %p7, align 4
  %p8 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 8
  store i32 %a8, ptr addrspace(1) %p8, align 4
  %p9 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 9
  store i32 %a9, ptr addrspace(1) %p9, align 4
  %p10 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 10
  store i32 %a10, ptr addrspace(1) %p10, align 4
  %p11 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 11
  store i32 %a11, ptr addrspace(1) %p11, align 4
  %p12 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 12
  store i32 %a12, ptr addrspace(1) %p12, align 4
  %p13 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 13
  store i32 %a13, ptr addrspace(1) %p13, align 4
  %p14 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 14
  store i32 %a14, ptr addrspace(1) %p14, align 4
  %p15 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 15
  store i32 %a15, ptr addrspace(1) %p15, align 4
  %p16 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 16
  store i32 %a16, ptr addrspace(1) %p16, align 4
  %p17 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 17
  store i32 %a17, ptr addrspace(1) %p17, align 4
  %p18 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 18
  store i32 %a18, ptr addrspace(1) %p18, align 4
  %p19 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 19
  store i32 %a19, ptr addrspace(1) %p19, align 4
  %p20 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 20
  store i32 %a20, ptr addrspace(1) %p20, align 4
  %p21 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 21
  store i32 %a21, ptr addrspace(1) %p21, align 4
  %p22 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 22
  store i32 %a22, ptr addrspace(1) %p22, align 4
  %p23 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 23
  store i32 %a23, ptr addrspace(1) %p23, align 4
  %p24 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 24
  store i32 %a24, ptr addrspace(1) %p24, align 4
  %p25 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 25
  store i32 %a25, ptr addrspace(1) %p25, align 4
  %p26 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 26
  store i32 %a26, ptr addrspace(1) %p26, align 4
  %p27 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 27
  store i32 %a27, ptr addrspace(1) %p27, align 4
  %p28 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 28
  store i32 %a28, ptr addrspace(1) %p28, align 4
  %p29 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 29
  store i32 %a29, ptr addrspace(1) %p29, align 4
  %p30 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 30
  store i32 %a30, ptr addrspace(1) %p30, align 4
  ret void
}
define void @last_input(i32 %a30, ptr addrspace(1) %out) {
  %p30 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 30
  store i32 %a30, ptr addrspace(1) %p30, align 4
  ret void
}
define void @input_beyond(i32 %a31, ptr addrspace(1) %out) {
  %p31 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 31
  store i32 %a31, ptr addrspace(1) %p31, align 4
  ret void
}
!air.version = !{!0}
!air.vertex = !{!85, !91, !97}
!air.kernel = !{!131, !135, !139}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{}
!20 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!21 = !{!"air.vertex_output", !"user(locn0)", !"air.arg_type_name", !"float4", !"air.arg_name", !"o0"}
!22 = !{!"air.vertex_output", !"user(locn1)", !"air.arg_type_name", !"half3", !"air.arg_name", !"o1"}
!23 = !{!"air.vertex_output", !"user(locn2)", !"air.arg_type_name", !"int", !"air.arg_name", !"o2"}
!24 = !{!"air.vertex_output", !"user(locn3)", !"air.arg_type_name", !"ushort2", !"air.arg_name", !"o3"}
!25 = !{!"air.vertex_output", !"user(locn4)", !"air.arg_type_name", !"uchar4", !"air.arg_name", !"o4"}
!26 = !{!"air.vertex_output", !"user(locn5)", !"air.arg_type_name", !"float", !"air.arg_name", !"o5"}
!27 = !{!"air.vertex_output", !"user(locn6)", !"air.arg_type_name", !"uint2", !"air.arg_name", !"o6"}
!28 = !{!"air.vertex_output", !"user(locn7)", !"air.arg_type_name", !"short", !"air.arg_name", !"o7"}
!29 = !{!"air.vertex_output", !"user(locn8)", !"air.arg_type_name", !"float4", !"air.arg_name", !"o8"}
!30 = !{!"air.vertex_output", !"user(locn9)", !"air.arg_type_name", !"half3", !"air.arg_name", !"o9"}
!31 = !{!"air.vertex_output", !"user(locn10)", !"air.arg_type_name", !"int", !"air.arg_name", !"o10"}
!32 = !{!"air.vertex_output", !"user(locn11)", !"air.arg_type_name", !"ushort2", !"air.arg_name", !"o11"}
!33 = !{!"air.vertex_output", !"user(locn12)", !"air.arg_type_name", !"uchar4", !"air.arg_name", !"o12"}
!34 = !{!"air.vertex_output", !"user(locn13)", !"air.arg_type_name", !"float", !"air.arg_name", !"o13"}
!35 = !{!"air.vertex_output", !"user(locn14)", !"air.arg_type_name", !"uint2", !"air.arg_name", !"o14"}
!36 = !{!"air.vertex_output", !"user(locn15)", !"air.arg_type_name", !"short", !"air.arg_name", !"o15"}
!37 = !{!"air.vertex_output", !"user(locn16)", !"air.arg_type_name", !"float4", !"air.arg_name", !"o16"}
!38 = !{!"air.vertex_output", !"user(locn17)", !"air.arg_type_name", !"half3", !"air.arg_name", !"o17"}
!39 = !{!"air.vertex_output", !"user(locn18)", !"air.arg_type_name", !"int", !"air.arg_name", !"o18"}
!40 = !{!"air.vertex_output", !"user(locn19)", !"air.arg_type_name", !"ushort2", !"air.arg_name", !"o19"}
!41 = !{!"air.vertex_output", !"user(locn20)", !"air.arg_type_name", !"uchar4", !"air.arg_name", !"o20"}
!42 = !{!"air.vertex_output", !"user(locn21)", !"air.arg_type_name", !"float", !"air.arg_name", !"o21"}
!43 = !{!"air.vertex_output", !"user(locn22)", !"air.arg_type_name", !"uint2", !"air.arg_name", !"o22"}
!44 = !{!"air.vertex_output", !"user(locn23)", !"air.arg_type_name", !"short", !"air.arg_name", !"o23"}
!45 = !{!"air.vertex_output", !"user(locn24)", !"air.arg_type_name", !"float4", !"air.arg_name", !"o24"}
!46 = !{!"air.vertex_output", !"user(locn25)", !"air.arg_type_name", !"half3", !"air.arg_name", !"o25"}
!47 = !{!"air.vertex_output", !"user(locn26)", !"air.arg_type_name", !"int", !"air.arg_name", !"o26"}
!48 = !{!"air.vertex_output", !"user(locn27)", !"air.arg_type_name", !"ushort2", !"air.arg_name", !"o27"}
!49 = !{!"air.vertex_output", !"user(locn28)", !"air.arg_type_name", !"uchar4", !"air.arg_name", !"o28"}
!50 = !{!"air.vertex_output", !"user(locn29)", !"air.arg_type_name", !"float", !"air.arg_name", !"o29"}
!51 = !{!"air.vertex_output", !"user(locn30)", !"air.arg_type_name", !"uint2", !"air.arg_name", !"o30"}
!52 = !{i32 0, !"air.vertex_input", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a0"}
!53 = !{i32 1, !"air.vertex_input", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"half3", !"air.arg_name", !"a1"}
!54 = !{i32 2, !"air.vertex_input", !"air.location_index", i32 2, i32 1, !"air.arg_type_name", !"int", !"air.arg_name", !"a2"}
!55 = !{i32 3, !"air.vertex_input", !"air.location_index", i32 3, i32 1, !"air.arg_type_name", !"ushort2", !"air.arg_name", !"a3"}
!56 = !{i32 4, !"air.vertex_input", !"air.location_index", i32 4, i32 1, !"air.arg_type_name", !"uchar4", !"air.arg_name", !"a4"}
!57 = !{i32 5, !"air.vertex_input", !"air.location_index", i32 5, i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"a5"}
!58 = !{i32 6, !"air.vertex_input", !"air.location_index", i32 6, i32 1, !"air.arg_type_name", !"uint2", !"air.arg_name", !"a6"}
!59 = !{i32 7, !"air.vertex_input", !"air.location_index", i32 7, i32 1, !"air.arg_type_name", !"short", !"air.arg_name", !"a7"}
!60 = !{i32 8, !"air.vertex_input", !"air.location_index", i32 8, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a8"}
!61 = !{i32 9, !"air.vertex_input", !"air.location_index", i32 9, i32 1, !"air.arg_type_name", !"half3", !"air.arg_name", !"a9"}
!62 = !{i32 10, !"air.vertex_input", !"air.location_index", i32 10, i32 1, !"air.arg_type_name", !"int", !"air.arg_name", !"a10"}
!63 = !{i32 11, !"air.vertex_input", !"air.location_index", i32 11, i32 1, !"air.arg_type_name", !"ushort2", !"air.arg_name", !"a11"}
!64 = !{i32 12, !"air.vertex_input", !"air.location_index", i32 12, i32 1, !"air.arg_type_name", !"uchar4", !"air.arg_name", !"a12"}
!65 = !{i32 13, !"air.vertex_input", !"air.location_index", i32 13, i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"a13"}
!66 = !{i32 14, !"air.vertex_input", !"air.location_index", i32 14, i32 1, !"air.arg_type_name", !"uint2", !"air.arg_name", !"a14"}
!67 = !{i32 15, !"air.vertex_input", !"air.location_index", i32 15, i32 1, !"air.arg_type_name", !"short", !"air.arg_name", !"a15"}
!68 = !{i32 16, !"air.vertex_input", !"air.location_index", i32 16, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a16"}
!69 = !{i32 17, !"air.vertex_input", !"air.location_index", i32 17, i32 1, !"air.arg_type_name", !"half3", !"air.arg_name", !"a17"}
!70 = !{i32 18, !"air.vertex_input", !"air.location_index", i32 18, i32 1, !"air.arg_type_name", !"int", !"air.arg_name", !"a18"}
!71 = !{i32 19, !"air.vertex_input", !"air.location_index", i32 19, i32 1, !"air.arg_type_name", !"ushort2", !"air.arg_name", !"a19"}
!72 = !{i32 20, !"air.vertex_input", !"air.location_index", i32 20, i32 1, !"air.arg_type_name", !"uchar4", !"air.arg_name", !"a20"}
!73 = !{i32 21, !"air.vertex_input", !"air.location_index", i32 21, i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"a21"}
!74 = !{i32 22, !"air.vertex_input", !"air.location_index", i32 22, i32 1, !"air.arg_type_name", !"uint2", !"air.arg_name", !"a22"}
!75 = !{i32 23, !"air.vertex_input", !"air.location_index", i32 23, i32 1, !"air.arg_type_name", !"short", !"air.arg_name", !"a23"}
!76 = !{i32 24, !"air.vertex_input", !"air.location_index", i32 24, i32 1, !"air.arg_type_name", !"float4", !"air.arg_name", !"a24"}
!77 = !{i32 25, !"air.vertex_input", !"air.location_index", i32 25, i32 1, !"air.arg_type_name", !"half3", !"air.arg_name", !"a25"}
!78 = !{i32 26, !"air.vertex_input", !"air.location_index", i32 26, i32 1, !"air.arg_type_name", !"int", !"air.arg_name", !"a26"}
!79 = !{i32 27, !"air.vertex_input", !"air.location_index", i32 27, i32 1, !"air.arg_type_name", !"ushort2", !"air.arg_name", !"a27"}
!80 = !{i32 28, !"air.vertex_input", !"air.location_index", i32 28, i32 1, !"air.arg_type_name", !"uchar4", !"air.arg_name", !"a28"}
!81 = !{i32 29, !"air.vertex_input", !"air.location_index", i32 29, i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"a29"}
!82 = !{i32 30, !"air.vertex_input", !"air.location_index", i32 30, i32 1, !"air.arg_type_name", !"uint2", !"air.arg_name", !"a30"}
!83 = !{!20, !21, !22, !23, !24, !25, !26, !27, !28, !29, !30, !31, !32, !33, !34, !35, !36, !37, !38, !39, !40, !41, !42, !43, !44, !45, !46, !47, !48, !49, !50, !51}
!84 = !{!52, !53, !54, !55, !56, !57, !58, !59, !60, !61, !62, !63, !64, !65, !66, !67, !68, !69, !70, !71, !72, !73, !74, !75, !76, !77, !78, !79, !80, !81, !82}
!85 = !{ptr @many, !83, !84}
!86 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!87 = !{!"air.vertex_output", !"user(locn30)", !"air.arg_type_name", !"uint2", !"air.arg_name", !"o30"}
!88 = !{i32 0, !"air.vertex_input", !"air.location_index", i32 30, i32 1, !"air.arg_type_name", !"uint2", !"air.arg_name", !"a30"}
!89 = !{!86, !87}
!90 = !{!88}
!91 = !{ptr @last, !89, !90}
!92 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"at"}
!93 = !{!"air.vertex_output", !"user(locn31)", !"air.arg_type_name", !"short", !"air.arg_name", !"o31"}
!94 = !{i32 0, !"air.vertex_input", !"air.location_index", i32 31, i32 1, !"air.arg_type_name", !"short", !"air.arg_name", !"a31"}
!95 = !{!92, !93}
!96 = !{!94}
!97 = !{ptr @beyond, !95, !96}
!98 = !{i32 0, !"air.stage_in", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a0"}
!99 = !{i32 1, !"air.stage_in", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a1"}
!100 = !{i32 2, !"air.stage_in", !"air.location_index", i32 2, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a2"}
!101 = !{i32 3, !"air.stage_in", !"air.location_index", i32 3, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a3"}
!102 = !{i32 4, !"air.stage_in", !"air.location_index", i32 4, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a4"}
!103 = !{i32 5, !"air.stage_in", !"air.location_index", i32 5, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a5"}
!104 = !{i32 6, !"air.stage_in", !"air.location_index", i32 6, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a6"}
!105 = !{i32 7, !"air.stage_in", !"air.location_index", i32 7, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a7"}
!106 = !{i32 8, !"air.stage_in", !"air.location_index", i32 8, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a8"}
!107 = !{i32 9, !"air.stage_in", !"air.location_index", i32 9, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a9"}
!108 = !{i32 10, !"air.stage_in", !"air.location_index", i32 10, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a10"}
!109 = !{i32 11, !"air.stage_in", !"air.location_index", i32 11, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a11"}
!110 = !{i32 12, !"air.stage_in", !"air.location_index", i32 12, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a12"}
!111 = !{i32 13, !"air.stage_in", !"air.location_index", i32 13, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a13"}
!112 = !{i32 14, !"air.stage_in", !"air.location_index", i32 14, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a14"}
!113 = !{i32 15, !"air.stage_in", !"air.location_index", i32 15, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a15"}
!114 = !{i32 16, !"air.stage_in", !"air.location_index", i32 16, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a16"}
!115 = !{i32 17, !"air.stage_in", !"air.location_index", i32 17, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a17"}
!116 = !{i32 18, !"air.stage_in", !"air.location_index", i32 18, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a18"}
!117 = !{i32 19, !"air.stage_in", !"air.location_index", i32 19, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a19"}
!118 = !{i32 20, !"air.stage_in", !"air.location_index", i32 20, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a20"}
!119 = !{i32 21, !"air.stage_in", !"air.location_index", i32 21, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a21"}
!120 = !{i32 22, !"air.stage_in", !"air.location_index", i32 22, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a22"}
!121 = !{i32 23, !"air.stage_in", !"air.location_index", i32 23, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a23"}
!122 = !{i32 24, !"air.stage_in", !"air.location_index", i32 24, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a24"}
!123 = !{i32 25, !"air.stage_in", !"air.location_index", i32 25, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a25"}
!124 = !{i32 26, !"air.stage_in", !"air.location_index", i32 26, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a26"}
!125 = !{i32 27, !"air.stage_in", !"air.location_index", i32 27, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a27"}
!126 = !{i32 28, !"air.stage_in", !"air.location_index", i32 28, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a28"}
!127 = !{i32 29, !"air.stage_in", !"air.location_index", i32 29, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a29"}
!128 = !{i32 30, !"air.stage_in", !"air.location_index", i32 30, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a30"}
!129 = !{i32 31, !"air.buffer", !"air.location_index", i32 30, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!130 = !{!98, !99, !100, !101, !102, !103, !104, !105, !106, !107, !108, !109, !110, !111, !112, !113, !114, !115, !116, !117, !118, !119, !120, !121, !122, !123, !124, !125, !126, !127, !128, !129}
!131 = !{ptr @many_inputs, !1, !130}
!132 = !{i32 0, !"air.stage_in", !"air.location_index", i32 30, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a30"}
!133 = !{i32 1, !"air.buffer", !"air.location_index", i32 30, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!134 = !{!132, !133}
!135 = !{ptr @last_input, !1, !134}
!136 = !{i32 0, !"air.stage_in", !"air.location_index", i32 31, i32 1, !"air.arg_type_name", !"uint", !"air.arg_name", !"a31"}
!137 = !{i32 1, !"air.buffer", !"air.location_index", i32 30, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!138 = !{!136, !137}
!139 = !{ptr @input_beyond, !1, !138}
