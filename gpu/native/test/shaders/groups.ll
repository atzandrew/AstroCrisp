; What a kernel learns about its group, and threadgroup memory of its own and of two arguments, for any size of group and grid (../native_groups.c has the
; same in C). Each thread of the grid writes 8 words: place in the group, index in the group, size of this group, size as asked for, number of the group, number
; of groups, what it found in threadgroup memory, and number of its SIMD group + 65536 * their number.
;   groups:      a barrier that all threads come to
;   groups_if:   those from 'stay' on end before it
;   groups_loop: two barriers in each of 'rounds' rounds
;   groups_enter: the same, but those from 'stay' on end before the loop
;   groups_some: thread i leaves the loop after 1 + i % 3 rounds
;   groups_middle: the same, but those with an even i in the middle of a round, between its barriers
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

@own = internal unnamed_addr addrspace(3) global [4 x i32] undef, align 4
declare void @air.wg.barrier(i32, i32, i32)

define void @groups(ptr addrspace(1) %out, ptr addrspace(2) %ps, ptr addrspace(3) %a, ptr addrspace(3) %b, i32 %i, <3 x i32> %p, <3 x i32> %l, <3 x i32> %g, <3 x i32> %here, <3 x i32> %asked, <3 x i32> %groups, <3 x i32> %grid, i32 %sg, i32 %sgs) {
  %px = extractelement <3 x i32> %p, i64 0
  %py = extractelement <3 x i32> %p, i64 1
  %pz = extractelement <3 x i32> %p, i64 2
  %lx = extractelement <3 x i32> %l, i64 0
  %ly = extractelement <3 x i32> %l, i64 1
  %lz = extractelement <3 x i32> %l, i64 2
  %gx = extractelement <3 x i32> %g, i64 0
  %gy = extractelement <3 x i32> %g, i64 1
  %gz = extractelement <3 x i32> %g, i64 2
  %herex = extractelement <3 x i32> %here, i64 0
  %herey = extractelement <3 x i32> %here, i64 1
  %herez = extractelement <3 x i32> %here, i64 2
  %askedx = extractelement <3 x i32> %asked, i64 0
  %askedy = extractelement <3 x i32> %asked, i64 1
  %askedz = extractelement <3 x i32> %asked, i64 2
  %groupsx = extractelement <3 x i32> %groups, i64 0
  %groupsy = extractelement <3 x i32> %groups, i64 1
  %groupsz = extractelement <3 x i32> %groups, i64 2
  %gridx = extractelement <3 x i32> %grid, i64 0
  %gridy = extractelement <3 x i32> %grid, i64 1
  %gridz = extractelement <3 x i32> %grid, i64 2
  %l1 = shl i32 %ly, 11
  %l2 = shl i32 %lz, 22
  %l3 = or i32 %lx, %l1
  %lw = or i32 %l3, %l2
  %here1 = shl i32 %herey, 11
  %here2 = shl i32 %herez, 22
  %here3 = or i32 %herex, %here1
  %herew = or i32 %here3, %here2
  %asked1 = shl i32 %askedy, 11
  %asked2 = shl i32 %askedz, 22
  %asked3 = or i32 %askedx, %asked1
  %askedw = or i32 %asked3, %asked2
  %g1 = shl i32 %gy, 11
  %g2 = shl i32 %gz, 22
  %g3 = or i32 %gx, %g1
  %gw = or i32 %g3, %g2
  %groups1 = shl i32 %groupsy, 11
  %groups2 = shl i32 %groupsz, 22
  %groups3 = or i32 %groupsx, %groups1
  %groupsw = or i32 %groups3, %groups2
  %q0 = mul i32 %pz, %gridy
  %q1 = add i32 %q0, %py
  %q2 = mul i32 %q1, %gridx
  %q3 = add i32 %q2, %px
  %to = shl i32 %q3, 3
  %n0 = mul i32 %herex, %herey
  %n = mul i32 %n0, %herez
  %sgs1 = shl i32 %sgs, 16
  %sgw = or i32 %sg, %sgs1
  %t0 = add i32 %to, 0
  %o064 = zext i32 %t0 to i64
  %o0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o064
  store i32 %lw, ptr addrspace(1) %o0, align 4
  %t1 = add i32 %to, 1
  %o164 = zext i32 %t1 to i64
  %o1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o164
  store i32 %i, ptr addrspace(1) %o1, align 4
  %t2 = add i32 %to, 2
  %o264 = zext i32 %t2 to i64
  %o2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o264
  store i32 %herew, ptr addrspace(1) %o2, align 4
  %t3 = add i32 %to, 3
  %o364 = zext i32 %t3 to i64
  %o3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o364
  store i32 %askedw, ptr addrspace(1) %o3, align 4
  %t4 = add i32 %to, 4
  %o464 = zext i32 %t4 to i64
  %o4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o464
  store i32 %gw, ptr addrspace(1) %o4, align 4
  %t5 = add i32 %to, 5
  %o564 = zext i32 %t5 to i64
  %o5 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o564
  store i32 %groupsw, ptr addrspace(1) %o5, align 4
  %t7 = add i32 %to, 7
  %o764 = zext i32 %t7 to i64
  %o7 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o764
  store i32 %sgw, ptr addrspace(1) %o7, align 4
  %t6 = add i32 %to, 6
  %o664 = zext i32 %t6 to i64
  %o6 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o664
  store i32 1, ptr addrspace(1) %o6, align 4
  %stay0 = load i32, ptr addrspace(2) %ps, align 4
  %prounds = getelementptr inbounds i32, ptr addrspace(2) %ps, i64 1
  %rounds = load i32, ptr addrspace(2) %prounds, align 4
  %m0 = mul i32 %gx, 5000
  %m1 = mul i32 %gy, 70000
  %m2 = mul i32 %gz, 900001
  %m3 = mul i32 %i, 3
  %m4 = add i32 %m0, %m1
  %m5 = add i32 %m2, %m3
  %mix = add i32 %m4, %m5
  %am64 = zext i32 %i to i64
  %am = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %am64
  store i32 %mix, ptr addrspace(3) %am, align 4
  %bm64 = zext i32 %i to i64
  %bm = getelementptr inbounds i32, ptr addrspace(3) %b, i64 %bm64
  %sq = mul i32 %i, %i
  store i32 %sq, ptr addrspace(3) %bm, align 4
  %low = icmp ult i32 %i, 4
  br i1 %low, label %mine, label %meet
mine:
  %om64 = zext i32 %i to i64
  %om = getelementptr inbounds i32, ptr addrspace(3) @own, i64 %om64
  %ov0 = add i32 %i, 1
  %ov = add i32 %ov0, %gx
  store i32 %ov, ptr addrspace(3) %om, align 4
  br label %meet
meet:
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %i1 = add i32 %i, 1
  %nx = urem i32 %i1, %n
  %an64 = zext i32 %nx to i64
  %an = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %an64
  %av = load i32, ptr addrspace(3) %an, align 4
  %s1 = sub i32 %n, 1
  %rv = sub i32 %s1, %i
  %bn64 = zext i32 %rv to i64
  %bn = getelementptr inbounds i32, ptr addrspace(3) %b, i64 %bn64
  %bv = load i32, ptr addrspace(3) %bn, align 4
  %l4 = icmp ult i32 %n, 4
  %four = select i1 %l4, i32 %n, i32 4
  %ow = urem i32 %i, %four
  %on64 = zext i32 %ow to i64
  %onp = getelementptr inbounds i32, ptr addrspace(3) @own, i64 %on64
  %owv = load i32, ptr addrspace(3) %onp, align 4
  %r0 = add i32 %av, %bv
  %r1 = add i32 %r0, %owv
  store i32 %r1, ptr addrspace(1) %o6, align 4
  ret void
}

define void @groups_if(ptr addrspace(1) %out, ptr addrspace(2) %ps, ptr addrspace(3) %a, ptr addrspace(3) %b, i32 %i, <3 x i32> %p, <3 x i32> %l, <3 x i32> %g, <3 x i32> %here, <3 x i32> %asked, <3 x i32> %groups, <3 x i32> %grid, i32 %sg, i32 %sgs) {
  %px = extractelement <3 x i32> %p, i64 0
  %py = extractelement <3 x i32> %p, i64 1
  %pz = extractelement <3 x i32> %p, i64 2
  %lx = extractelement <3 x i32> %l, i64 0
  %ly = extractelement <3 x i32> %l, i64 1
  %lz = extractelement <3 x i32> %l, i64 2
  %gx = extractelement <3 x i32> %g, i64 0
  %gy = extractelement <3 x i32> %g, i64 1
  %gz = extractelement <3 x i32> %g, i64 2
  %herex = extractelement <3 x i32> %here, i64 0
  %herey = extractelement <3 x i32> %here, i64 1
  %herez = extractelement <3 x i32> %here, i64 2
  %askedx = extractelement <3 x i32> %asked, i64 0
  %askedy = extractelement <3 x i32> %asked, i64 1
  %askedz = extractelement <3 x i32> %asked, i64 2
  %groupsx = extractelement <3 x i32> %groups, i64 0
  %groupsy = extractelement <3 x i32> %groups, i64 1
  %groupsz = extractelement <3 x i32> %groups, i64 2
  %gridx = extractelement <3 x i32> %grid, i64 0
  %gridy = extractelement <3 x i32> %grid, i64 1
  %gridz = extractelement <3 x i32> %grid, i64 2
  %l1 = shl i32 %ly, 11
  %l2 = shl i32 %lz, 22
  %l3 = or i32 %lx, %l1
  %lw = or i32 %l3, %l2
  %here1 = shl i32 %herey, 11
  %here2 = shl i32 %herez, 22
  %here3 = or i32 %herex, %here1
  %herew = or i32 %here3, %here2
  %asked1 = shl i32 %askedy, 11
  %asked2 = shl i32 %askedz, 22
  %asked3 = or i32 %askedx, %asked1
  %askedw = or i32 %asked3, %asked2
  %g1 = shl i32 %gy, 11
  %g2 = shl i32 %gz, 22
  %g3 = or i32 %gx, %g1
  %gw = or i32 %g3, %g2
  %groups1 = shl i32 %groupsy, 11
  %groups2 = shl i32 %groupsz, 22
  %groups3 = or i32 %groupsx, %groups1
  %groupsw = or i32 %groups3, %groups2
  %q0 = mul i32 %pz, %gridy
  %q1 = add i32 %q0, %py
  %q2 = mul i32 %q1, %gridx
  %q3 = add i32 %q2, %px
  %to = shl i32 %q3, 3
  %n0 = mul i32 %herex, %herey
  %n = mul i32 %n0, %herez
  %sgs1 = shl i32 %sgs, 16
  %sgw = or i32 %sg, %sgs1
  %t0 = add i32 %to, 0
  %o064 = zext i32 %t0 to i64
  %o0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o064
  store i32 %lw, ptr addrspace(1) %o0, align 4
  %t1 = add i32 %to, 1
  %o164 = zext i32 %t1 to i64
  %o1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o164
  store i32 %i, ptr addrspace(1) %o1, align 4
  %t2 = add i32 %to, 2
  %o264 = zext i32 %t2 to i64
  %o2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o264
  store i32 %herew, ptr addrspace(1) %o2, align 4
  %t3 = add i32 %to, 3
  %o364 = zext i32 %t3 to i64
  %o3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o364
  store i32 %askedw, ptr addrspace(1) %o3, align 4
  %t4 = add i32 %to, 4
  %o464 = zext i32 %t4 to i64
  %o4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o464
  store i32 %gw, ptr addrspace(1) %o4, align 4
  %t5 = add i32 %to, 5
  %o564 = zext i32 %t5 to i64
  %o5 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o564
  store i32 %groupsw, ptr addrspace(1) %o5, align 4
  %t7 = add i32 %to, 7
  %o764 = zext i32 %t7 to i64
  %o7 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o764
  store i32 %sgw, ptr addrspace(1) %o7, align 4
  %t6 = add i32 %to, 6
  %o664 = zext i32 %t6 to i64
  %o6 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o664
  store i32 1, ptr addrspace(1) %o6, align 4
  %stay0 = load i32, ptr addrspace(2) %ps, align 4
  %prounds = getelementptr inbounds i32, ptr addrspace(2) %ps, i64 1
  %rounds = load i32, ptr addrspace(2) %prounds, align 4
  %m0 = mul i32 %gx, 5000
  %m1 = mul i32 %gy, 70000
  %m2 = mul i32 %gz, 900001
  %m3 = mul i32 %i, 3
  %m4 = add i32 %m0, %m1
  %m5 = add i32 %m2, %m3
  %mix = add i32 %m4, %m5
  %few = icmp ult i32 %stay0, %n
  %s = select i1 %few, i32 %stay0, i32 %n
  %gone = icmp uge i32 %i, %s
  br i1 %gone, label %end, label %on
on:
  %am64 = zext i32 %i to i64
  %am = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %am64
  store i32 %mix, ptr addrspace(3) %am, align 4
  %bm64 = zext i32 %i to i64
  %bm = getelementptr inbounds i32, ptr addrspace(3) %b, i64 %bm64
  %sq = mul i32 %i, %i
  store i32 %sq, ptr addrspace(3) %bm, align 4
  %low = icmp ult i32 %i, 4
  br i1 %low, label %mine, label %meet
mine:
  %om64 = zext i32 %i to i64
  %om = getelementptr inbounds i32, ptr addrspace(3) @own, i64 %om64
  %ov0 = add i32 %i, 1
  %ov = add i32 %ov0, %gx
  store i32 %ov, ptr addrspace(3) %om, align 4
  br label %meet
meet:
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %i1 = add i32 %i, 1
  %nx = urem i32 %i1, %s
  %an64 = zext i32 %nx to i64
  %an = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %an64
  %av = load i32, ptr addrspace(3) %an, align 4
  %s1 = sub i32 %s, 1
  %rv = sub i32 %s1, %i
  %bn64 = zext i32 %rv to i64
  %bn = getelementptr inbounds i32, ptr addrspace(3) %b, i64 %bn64
  %bv = load i32, ptr addrspace(3) %bn, align 4
  %l4 = icmp ult i32 %s, 4
  %four = select i1 %l4, i32 %s, i32 4
  %ow = urem i32 %i, %four
  %on64 = zext i32 %ow to i64
  %onp = getelementptr inbounds i32, ptr addrspace(3) @own, i64 %on64
  %owv = load i32, ptr addrspace(3) %onp, align 4
  %r0 = add i32 %av, %bv
  %r1 = add i32 %r0, %owv
  store i32 %r1, ptr addrspace(1) %o6, align 4
  br label %end
end:
  ret void
}

define void @groups_loop(ptr addrspace(1) %out, ptr addrspace(2) %ps, ptr addrspace(3) %a, ptr addrspace(3) %b, i32 %i, <3 x i32> %p, <3 x i32> %l, <3 x i32> %g, <3 x i32> %here, <3 x i32> %asked, <3 x i32> %groups, <3 x i32> %grid, i32 %sg, i32 %sgs) {
  %px = extractelement <3 x i32> %p, i64 0
  %py = extractelement <3 x i32> %p, i64 1
  %pz = extractelement <3 x i32> %p, i64 2
  %lx = extractelement <3 x i32> %l, i64 0
  %ly = extractelement <3 x i32> %l, i64 1
  %lz = extractelement <3 x i32> %l, i64 2
  %gx = extractelement <3 x i32> %g, i64 0
  %gy = extractelement <3 x i32> %g, i64 1
  %gz = extractelement <3 x i32> %g, i64 2
  %herex = extractelement <3 x i32> %here, i64 0
  %herey = extractelement <3 x i32> %here, i64 1
  %herez = extractelement <3 x i32> %here, i64 2
  %askedx = extractelement <3 x i32> %asked, i64 0
  %askedy = extractelement <3 x i32> %asked, i64 1
  %askedz = extractelement <3 x i32> %asked, i64 2
  %groupsx = extractelement <3 x i32> %groups, i64 0
  %groupsy = extractelement <3 x i32> %groups, i64 1
  %groupsz = extractelement <3 x i32> %groups, i64 2
  %gridx = extractelement <3 x i32> %grid, i64 0
  %gridy = extractelement <3 x i32> %grid, i64 1
  %gridz = extractelement <3 x i32> %grid, i64 2
  %l1 = shl i32 %ly, 11
  %l2 = shl i32 %lz, 22
  %l3 = or i32 %lx, %l1
  %lw = or i32 %l3, %l2
  %here1 = shl i32 %herey, 11
  %here2 = shl i32 %herez, 22
  %here3 = or i32 %herex, %here1
  %herew = or i32 %here3, %here2
  %asked1 = shl i32 %askedy, 11
  %asked2 = shl i32 %askedz, 22
  %asked3 = or i32 %askedx, %asked1
  %askedw = or i32 %asked3, %asked2
  %g1 = shl i32 %gy, 11
  %g2 = shl i32 %gz, 22
  %g3 = or i32 %gx, %g1
  %gw = or i32 %g3, %g2
  %groups1 = shl i32 %groupsy, 11
  %groups2 = shl i32 %groupsz, 22
  %groups3 = or i32 %groupsx, %groups1
  %groupsw = or i32 %groups3, %groups2
  %q0 = mul i32 %pz, %gridy
  %q1 = add i32 %q0, %py
  %q2 = mul i32 %q1, %gridx
  %q3 = add i32 %q2, %px
  %to = shl i32 %q3, 3
  %n0 = mul i32 %herex, %herey
  %n = mul i32 %n0, %herez
  %sgs1 = shl i32 %sgs, 16
  %sgw = or i32 %sg, %sgs1
  %t0 = add i32 %to, 0
  %o064 = zext i32 %t0 to i64
  %o0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o064
  store i32 %lw, ptr addrspace(1) %o0, align 4
  %t1 = add i32 %to, 1
  %o164 = zext i32 %t1 to i64
  %o1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o164
  store i32 %i, ptr addrspace(1) %o1, align 4
  %t2 = add i32 %to, 2
  %o264 = zext i32 %t2 to i64
  %o2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o264
  store i32 %herew, ptr addrspace(1) %o2, align 4
  %t3 = add i32 %to, 3
  %o364 = zext i32 %t3 to i64
  %o3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o364
  store i32 %askedw, ptr addrspace(1) %o3, align 4
  %t4 = add i32 %to, 4
  %o464 = zext i32 %t4 to i64
  %o4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o464
  store i32 %gw, ptr addrspace(1) %o4, align 4
  %t5 = add i32 %to, 5
  %o564 = zext i32 %t5 to i64
  %o5 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o564
  store i32 %groupsw, ptr addrspace(1) %o5, align 4
  %t7 = add i32 %to, 7
  %o764 = zext i32 %t7 to i64
  %o7 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o764
  store i32 %sgw, ptr addrspace(1) %o7, align 4
  %t6 = add i32 %to, 6
  %o664 = zext i32 %t6 to i64
  %o6 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o664
  store i32 1, ptr addrspace(1) %o6, align 4
  %stay0 = load i32, ptr addrspace(2) %ps, align 4
  %prounds = getelementptr inbounds i32, ptr addrspace(2) %ps, i64 1
  %rounds = load i32, ptr addrspace(2) %prounds, align 4
  %m0 = mul i32 %gx, 5000
  %m1 = mul i32 %gy, 70000
  %m2 = mul i32 %gz, 900001
  %m3 = mul i32 %i, 3
  %m4 = add i32 %m0, %m1
  %m5 = add i32 %m2, %m3
  %mix = add i32 %m4, %m5
  %count = add i32 %rounds, 0
  %am64 = zext i32 %i to i64
  %am = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %am64
  %i1 = add i32 %i, 1
  %nx = urem i32 %i1, %n
  %an64 = zext i32 %nx to i64
  %an = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %an64
  br label %top
top:
  %r = phi i32 [0, %0], [%r2, %top]
  %sum = phi i32 [0, %0], [%sum2, %top]
  %r11 = mul i32 %r, 11
  %v = add i32 %mix, %r11
  store i32 %v, ptr addrspace(3) %am, align 4
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %x = load i32, ptr addrspace(3) %an, align 4
  %sum3 = mul i32 %sum, 3
  %sum2 = add i32 %sum3, %x
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %r2 = add i32 %r, 1
  %more = icmp ult i32 %r2, %count
  br i1 %more, label %top, label %end
end:
  store i32 %sum2, ptr addrspace(1) %o6, align 4
  ret void
}

define void @groups_enter(ptr addrspace(1) %out, ptr addrspace(2) %ps, ptr addrspace(3) %a, ptr addrspace(3) %b, i32 %i, <3 x i32> %p, <3 x i32> %l, <3 x i32> %g, <3 x i32> %here, <3 x i32> %asked, <3 x i32> %groups, <3 x i32> %grid, i32 %sg, i32 %sgs) {
  %px = extractelement <3 x i32> %p, i64 0
  %py = extractelement <3 x i32> %p, i64 1
  %pz = extractelement <3 x i32> %p, i64 2
  %lx = extractelement <3 x i32> %l, i64 0
  %ly = extractelement <3 x i32> %l, i64 1
  %lz = extractelement <3 x i32> %l, i64 2
  %gx = extractelement <3 x i32> %g, i64 0
  %gy = extractelement <3 x i32> %g, i64 1
  %gz = extractelement <3 x i32> %g, i64 2
  %herex = extractelement <3 x i32> %here, i64 0
  %herey = extractelement <3 x i32> %here, i64 1
  %herez = extractelement <3 x i32> %here, i64 2
  %askedx = extractelement <3 x i32> %asked, i64 0
  %askedy = extractelement <3 x i32> %asked, i64 1
  %askedz = extractelement <3 x i32> %asked, i64 2
  %groupsx = extractelement <3 x i32> %groups, i64 0
  %groupsy = extractelement <3 x i32> %groups, i64 1
  %groupsz = extractelement <3 x i32> %groups, i64 2
  %gridx = extractelement <3 x i32> %grid, i64 0
  %gridy = extractelement <3 x i32> %grid, i64 1
  %gridz = extractelement <3 x i32> %grid, i64 2
  %l1 = shl i32 %ly, 11
  %l2 = shl i32 %lz, 22
  %l3 = or i32 %lx, %l1
  %lw = or i32 %l3, %l2
  %here1 = shl i32 %herey, 11
  %here2 = shl i32 %herez, 22
  %here3 = or i32 %herex, %here1
  %herew = or i32 %here3, %here2
  %asked1 = shl i32 %askedy, 11
  %asked2 = shl i32 %askedz, 22
  %asked3 = or i32 %askedx, %asked1
  %askedw = or i32 %asked3, %asked2
  %g1 = shl i32 %gy, 11
  %g2 = shl i32 %gz, 22
  %g3 = or i32 %gx, %g1
  %gw = or i32 %g3, %g2
  %groups1 = shl i32 %groupsy, 11
  %groups2 = shl i32 %groupsz, 22
  %groups3 = or i32 %groupsx, %groups1
  %groupsw = or i32 %groups3, %groups2
  %q0 = mul i32 %pz, %gridy
  %q1 = add i32 %q0, %py
  %q2 = mul i32 %q1, %gridx
  %q3 = add i32 %q2, %px
  %to = shl i32 %q3, 3
  %n0 = mul i32 %herex, %herey
  %n = mul i32 %n0, %herez
  %sgs1 = shl i32 %sgs, 16
  %sgw = or i32 %sg, %sgs1
  %t0 = add i32 %to, 0
  %o064 = zext i32 %t0 to i64
  %o0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o064
  store i32 %lw, ptr addrspace(1) %o0, align 4
  %t1 = add i32 %to, 1
  %o164 = zext i32 %t1 to i64
  %o1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o164
  store i32 %i, ptr addrspace(1) %o1, align 4
  %t2 = add i32 %to, 2
  %o264 = zext i32 %t2 to i64
  %o2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o264
  store i32 %herew, ptr addrspace(1) %o2, align 4
  %t3 = add i32 %to, 3
  %o364 = zext i32 %t3 to i64
  %o3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o364
  store i32 %askedw, ptr addrspace(1) %o3, align 4
  %t4 = add i32 %to, 4
  %o464 = zext i32 %t4 to i64
  %o4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o464
  store i32 %gw, ptr addrspace(1) %o4, align 4
  %t5 = add i32 %to, 5
  %o564 = zext i32 %t5 to i64
  %o5 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o564
  store i32 %groupsw, ptr addrspace(1) %o5, align 4
  %t7 = add i32 %to, 7
  %o764 = zext i32 %t7 to i64
  %o7 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o764
  store i32 %sgw, ptr addrspace(1) %o7, align 4
  %t6 = add i32 %to, 6
  %o664 = zext i32 %t6 to i64
  %o6 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o664
  store i32 1, ptr addrspace(1) %o6, align 4
  %stay0 = load i32, ptr addrspace(2) %ps, align 4
  %prounds = getelementptr inbounds i32, ptr addrspace(2) %ps, i64 1
  %rounds = load i32, ptr addrspace(2) %prounds, align 4
  %m0 = mul i32 %gx, 5000
  %m1 = mul i32 %gy, 70000
  %m2 = mul i32 %gz, 900001
  %m3 = mul i32 %i, 3
  %m4 = add i32 %m0, %m1
  %m5 = add i32 %m2, %m3
  %mix = add i32 %m4, %m5
  %count = add i32 %rounds, 0
  %few = icmp ult i32 %stay0, %n
  %s = select i1 %few, i32 %stay0, i32 %n
  %gone = icmp uge i32 %i, %s
  br i1 %gone, label %out_, label %on
on:
  %am64 = zext i32 %i to i64
  %am = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %am64
  %i1 = add i32 %i, 1
  %nx = urem i32 %i1, %s
  %an64 = zext i32 %nx to i64
  %an = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %an64
  br label %top
top:
  %r = phi i32 [0, %on], [%r2, %top]
  %sum = phi i32 [0, %on], [%sum2, %top]
  %r11 = mul i32 %r, 11
  %v = add i32 %mix, %r11
  store i32 %v, ptr addrspace(3) %am, align 4
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %x = load i32, ptr addrspace(3) %an, align 4
  %sum3 = mul i32 %sum, 3
  %sum2 = add i32 %sum3, %x
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %r2 = add i32 %r, 1
  %more = icmp ult i32 %r2, %count
  br i1 %more, label %top, label %end
end:
  store i32 %sum2, ptr addrspace(1) %o6, align 4
  br label %out_
out_:
  ret void
}

define void @groups_some(ptr addrspace(1) %out, ptr addrspace(2) %ps, ptr addrspace(3) %a, ptr addrspace(3) %b, i32 %i, <3 x i32> %p, <3 x i32> %l, <3 x i32> %g, <3 x i32> %here, <3 x i32> %asked, <3 x i32> %groups, <3 x i32> %grid, i32 %sg, i32 %sgs) {
  %px = extractelement <3 x i32> %p, i64 0
  %py = extractelement <3 x i32> %p, i64 1
  %pz = extractelement <3 x i32> %p, i64 2
  %lx = extractelement <3 x i32> %l, i64 0
  %ly = extractelement <3 x i32> %l, i64 1
  %lz = extractelement <3 x i32> %l, i64 2
  %gx = extractelement <3 x i32> %g, i64 0
  %gy = extractelement <3 x i32> %g, i64 1
  %gz = extractelement <3 x i32> %g, i64 2
  %herex = extractelement <3 x i32> %here, i64 0
  %herey = extractelement <3 x i32> %here, i64 1
  %herez = extractelement <3 x i32> %here, i64 2
  %askedx = extractelement <3 x i32> %asked, i64 0
  %askedy = extractelement <3 x i32> %asked, i64 1
  %askedz = extractelement <3 x i32> %asked, i64 2
  %groupsx = extractelement <3 x i32> %groups, i64 0
  %groupsy = extractelement <3 x i32> %groups, i64 1
  %groupsz = extractelement <3 x i32> %groups, i64 2
  %gridx = extractelement <3 x i32> %grid, i64 0
  %gridy = extractelement <3 x i32> %grid, i64 1
  %gridz = extractelement <3 x i32> %grid, i64 2
  %l1 = shl i32 %ly, 11
  %l2 = shl i32 %lz, 22
  %l3 = or i32 %lx, %l1
  %lw = or i32 %l3, %l2
  %here1 = shl i32 %herey, 11
  %here2 = shl i32 %herez, 22
  %here3 = or i32 %herex, %here1
  %herew = or i32 %here3, %here2
  %asked1 = shl i32 %askedy, 11
  %asked2 = shl i32 %askedz, 22
  %asked3 = or i32 %askedx, %asked1
  %askedw = or i32 %asked3, %asked2
  %g1 = shl i32 %gy, 11
  %g2 = shl i32 %gz, 22
  %g3 = or i32 %gx, %g1
  %gw = or i32 %g3, %g2
  %groups1 = shl i32 %groupsy, 11
  %groups2 = shl i32 %groupsz, 22
  %groups3 = or i32 %groupsx, %groups1
  %groupsw = or i32 %groups3, %groups2
  %q0 = mul i32 %pz, %gridy
  %q1 = add i32 %q0, %py
  %q2 = mul i32 %q1, %gridx
  %q3 = add i32 %q2, %px
  %to = shl i32 %q3, 3
  %n0 = mul i32 %herex, %herey
  %n = mul i32 %n0, %herez
  %sgs1 = shl i32 %sgs, 16
  %sgw = or i32 %sg, %sgs1
  %t0 = add i32 %to, 0
  %o064 = zext i32 %t0 to i64
  %o0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o064
  store i32 %lw, ptr addrspace(1) %o0, align 4
  %t1 = add i32 %to, 1
  %o164 = zext i32 %t1 to i64
  %o1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o164
  store i32 %i, ptr addrspace(1) %o1, align 4
  %t2 = add i32 %to, 2
  %o264 = zext i32 %t2 to i64
  %o2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o264
  store i32 %herew, ptr addrspace(1) %o2, align 4
  %t3 = add i32 %to, 3
  %o364 = zext i32 %t3 to i64
  %o3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o364
  store i32 %askedw, ptr addrspace(1) %o3, align 4
  %t4 = add i32 %to, 4
  %o464 = zext i32 %t4 to i64
  %o4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o464
  store i32 %gw, ptr addrspace(1) %o4, align 4
  %t5 = add i32 %to, 5
  %o564 = zext i32 %t5 to i64
  %o5 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o564
  store i32 %groupsw, ptr addrspace(1) %o5, align 4
  %t7 = add i32 %to, 7
  %o764 = zext i32 %t7 to i64
  %o7 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o764
  store i32 %sgw, ptr addrspace(1) %o7, align 4
  %t6 = add i32 %to, 6
  %o664 = zext i32 %t6 to i64
  %o6 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o664
  store i32 1, ptr addrspace(1) %o6, align 4
  %stay0 = load i32, ptr addrspace(2) %ps, align 4
  %prounds = getelementptr inbounds i32, ptr addrspace(2) %ps, i64 1
  %rounds = load i32, ptr addrspace(2) %prounds, align 4
  %m0 = mul i32 %gx, 5000
  %m1 = mul i32 %gy, 70000
  %m2 = mul i32 %gz, 900001
  %m3 = mul i32 %i, 3
  %m4 = add i32 %m0, %m1
  %m5 = add i32 %m2, %m3
  %mix = add i32 %m4, %m5
  %third = urem i32 %i, 3
  %count = add i32 %third, 1
  %am64 = zext i32 %i to i64
  %am = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %am64
  %i1 = add i32 %i, 1
  %nx = urem i32 %i1, %n
  %an64 = zext i32 %nx to i64
  %an = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %an64
  br label %top
top:
  %r = phi i32 [0, %0], [%r2, %top]
  %sum = phi i32 [0, %0], [%sum2, %top]
  %r11 = mul i32 %r, 11
  %v = add i32 %mix, %r11
  store i32 %v, ptr addrspace(3) %am, align 4
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %x = load i32, ptr addrspace(3) %an, align 4
  %sum3 = mul i32 %sum, 3
  %sum2 = add i32 %sum3, %x
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %r2 = add i32 %r, 1
  %more = icmp ult i32 %r2, %count
  br i1 %more, label %top, label %end
end:
  store i32 %sum2, ptr addrspace(1) %o6, align 4
  ret void
}

define void @groups_middle(ptr addrspace(1) %out, ptr addrspace(2) %ps, ptr addrspace(3) %a, ptr addrspace(3) %b, i32 %i, <3 x i32> %p, <3 x i32> %l, <3 x i32> %g, <3 x i32> %here, <3 x i32> %asked, <3 x i32> %groups, <3 x i32> %grid, i32 %sg, i32 %sgs) {
  %px = extractelement <3 x i32> %p, i64 0
  %py = extractelement <3 x i32> %p, i64 1
  %pz = extractelement <3 x i32> %p, i64 2
  %lx = extractelement <3 x i32> %l, i64 0
  %ly = extractelement <3 x i32> %l, i64 1
  %lz = extractelement <3 x i32> %l, i64 2
  %gx = extractelement <3 x i32> %g, i64 0
  %gy = extractelement <3 x i32> %g, i64 1
  %gz = extractelement <3 x i32> %g, i64 2
  %herex = extractelement <3 x i32> %here, i64 0
  %herey = extractelement <3 x i32> %here, i64 1
  %herez = extractelement <3 x i32> %here, i64 2
  %askedx = extractelement <3 x i32> %asked, i64 0
  %askedy = extractelement <3 x i32> %asked, i64 1
  %askedz = extractelement <3 x i32> %asked, i64 2
  %groupsx = extractelement <3 x i32> %groups, i64 0
  %groupsy = extractelement <3 x i32> %groups, i64 1
  %groupsz = extractelement <3 x i32> %groups, i64 2
  %gridx = extractelement <3 x i32> %grid, i64 0
  %gridy = extractelement <3 x i32> %grid, i64 1
  %gridz = extractelement <3 x i32> %grid, i64 2
  %l1 = shl i32 %ly, 11
  %l2 = shl i32 %lz, 22
  %l3 = or i32 %lx, %l1
  %lw = or i32 %l3, %l2
  %here1 = shl i32 %herey, 11
  %here2 = shl i32 %herez, 22
  %here3 = or i32 %herex, %here1
  %herew = or i32 %here3, %here2
  %asked1 = shl i32 %askedy, 11
  %asked2 = shl i32 %askedz, 22
  %asked3 = or i32 %askedx, %asked1
  %askedw = or i32 %asked3, %asked2
  %g1 = shl i32 %gy, 11
  %g2 = shl i32 %gz, 22
  %g3 = or i32 %gx, %g1
  %gw = or i32 %g3, %g2
  %groups1 = shl i32 %groupsy, 11
  %groups2 = shl i32 %groupsz, 22
  %groups3 = or i32 %groupsx, %groups1
  %groupsw = or i32 %groups3, %groups2
  %q0 = mul i32 %pz, %gridy
  %q1 = add i32 %q0, %py
  %q2 = mul i32 %q1, %gridx
  %q3 = add i32 %q2, %px
  %to = shl i32 %q3, 3
  %n0 = mul i32 %herex, %herey
  %n = mul i32 %n0, %herez
  %sgs1 = shl i32 %sgs, 16
  %sgw = or i32 %sg, %sgs1
  %t0 = add i32 %to, 0
  %o064 = zext i32 %t0 to i64
  %o0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o064
  store i32 %lw, ptr addrspace(1) %o0, align 4
  %t1 = add i32 %to, 1
  %o164 = zext i32 %t1 to i64
  %o1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o164
  store i32 %i, ptr addrspace(1) %o1, align 4
  %t2 = add i32 %to, 2
  %o264 = zext i32 %t2 to i64
  %o2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o264
  store i32 %herew, ptr addrspace(1) %o2, align 4
  %t3 = add i32 %to, 3
  %o364 = zext i32 %t3 to i64
  %o3 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o364
  store i32 %askedw, ptr addrspace(1) %o3, align 4
  %t4 = add i32 %to, 4
  %o464 = zext i32 %t4 to i64
  %o4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o464
  store i32 %gw, ptr addrspace(1) %o4, align 4
  %t5 = add i32 %to, 5
  %o564 = zext i32 %t5 to i64
  %o5 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o564
  store i32 %groupsw, ptr addrspace(1) %o5, align 4
  %t7 = add i32 %to, 7
  %o764 = zext i32 %t7 to i64
  %o7 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o764
  store i32 %sgw, ptr addrspace(1) %o7, align 4
  %t6 = add i32 %to, 6
  %o664 = zext i32 %t6 to i64
  %o6 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %o664
  store i32 1, ptr addrspace(1) %o6, align 4
  %stay0 = load i32, ptr addrspace(2) %ps, align 4
  %prounds = getelementptr inbounds i32, ptr addrspace(2) %ps, i64 1
  %rounds = load i32, ptr addrspace(2) %prounds, align 4
  %m0 = mul i32 %gx, 5000
  %m1 = mul i32 %gy, 70000
  %m2 = mul i32 %gz, 900001
  %m3 = mul i32 %i, 3
  %m4 = add i32 %m0, %m1
  %m5 = add i32 %m2, %m3
  %mix = add i32 %m4, %m5
  %third = urem i32 %i, 3
  %count = add i32 %third, 1
  %am64 = zext i32 %i to i64
  %am = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %am64
  %i1 = add i32 %i, 1
  %nx = urem i32 %i1, %n
  %an64 = zext i32 %nx to i64
  %an = getelementptr inbounds i32, ptr addrspace(3) %a, i64 %an64
  %bm64 = zext i32 %i to i64
  %bm = getelementptr inbounds i32, ptr addrspace(3) %b, i64 %bm64
  br label %top
top:
  %r = phi i32 [0, %0], [%r2, %rest]
  %sum = phi i32 [0, %0], [%sum2, %rest]
  %r11 = mul i32 %r, 11
  %v = add i32 %mix, %r11
  store i32 %v, ptr addrspace(3) %am, align 4
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %x = load i32, ptr addrspace(3) %an, align 4
  %sum3 = mul i32 %sum, 3
  %sum4 = add i32 %sum3, %x
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %r2 = add i32 %r, 1
  %more = icmp ult i32 %r2, %count
  %odd1 = and i32 %i, 1
  %odd = icmp ne i32 %odd1, 0
  br i1 %odd, label %rest, label %test
test:
  store i32 %r, ptr addrspace(3) %bm, align 4
  br i1 %more, label %rest, label %end
rest:
  store i32 %r2, ptr addrspace(3) %bm, align 4
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  %y = load i32, ptr addrspace(3) %bm, align 4
  %y7 = mul i32 %y, 7
  %sum2 = add i32 %sum4, %y7
  tail call void @air.wg.barrier(i32 2, i32 1, i32 1)
  br i1 %more, label %top, label %end
end:
  %last = phi i32 [%sum4, %test], [%sum2, %rest]
  store i32 %last, ptr addrspace(1) %o6, align 4
  ret void
}
!air.version = !{!0}
!air.kernel = !{!1, !2, !3, !4, !21, !22}
!0 = !{i32 2, i32 8, i32 0}
!1 = !{ptr @groups, !5, !6}
!2 = !{ptr @groups_if, !5, !6}
!3 = !{ptr @groups_loop, !5, !6}
!4 = !{ptr @groups_enter, !5, !6}
!21 = !{ptr @groups_some, !5, !6}
!22 = !{ptr @groups_middle, !5, !6}
!5 = !{}
!6 = !{!7, !8, !9, !10, !11, !12, !13, !14, !15, !16, !17, !18, !19, !20}
!7 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!8 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 8, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"ps"}
!9 = !{i32 2, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 3, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"a"}
!10 = !{i32 3, !"air.buffer", !"air.location_index", i32 5, i32 1, !"air.read_write", !"air.address_space", i32 3, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b"}
!11 = !{i32 4, !"air.thread_index_in_threadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"i"}
!12 = !{i32 5, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"p"}
!13 = !{i32 6, !"air.thread_position_in_threadgroup", !"air.arg_type_name", !"uint3", !"air.arg_name", !"l"}
!14 = !{i32 7, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"g"}
!15 = !{i32 8, !"air.threads_per_threadgroup", !"air.arg_type_name", !"uint3", !"air.arg_name", !"here"}
!16 = !{i32 9, !"air.dispatch_threads_per_threadgroup", !"air.arg_type_name", !"uint3", !"air.arg_name", !"asked"}
!17 = !{i32 10, !"air.threadgroups_per_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"groups"}
!18 = !{i32 11, !"air.threads_per_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"grid"}
!19 = !{i32 12, !"air.simdgroup_index_in_threadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"sg"}
!20 = !{i32 13, !"air.simdgroups_per_threadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"sgs"}
