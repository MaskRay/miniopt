; RUN: miniopt -verify -passes=loop-unroll,simplifycfg -S %s -o - | FileCheck %s

declare void @use(i32)
declare void @use64(i64)
declare i1 @test(i32)
declare void @once() noduplicate
declare i32 @__gxx_personality_v0(...)

; The tests are gone, offsets start at %0, and the phis change at the same time.
; The phi of one value is what loop-rotate leaves.
; CHECK-LABEL: @basic
; CHECK-NEXT:  [[A:%.*]] = load i32, ptr %0
; CHECK-NEXT:  [[B:%.*]] = xor i32 1, [[A]]
; CHECK-NEXT:  [[P1:%.*]] = getelementptr inbounds i8, ptr %0, i64 4
; CHECK-NEXT:  [[C:%.*]] = load i32, ptr [[P1]]
; CHECK-NEXT:  [[D:%.*]] = xor i32 2, [[C]]
; CHECK-NEXT:  [[P2:%.*]] = getelementptr inbounds i8, ptr %0, i64 8
; CHECK-NEXT:  [[E:%.*]] = load i32, ptr [[P2]]
; CHECK-NEXT:  [[F:%.*]] = xor i32 [[B]], [[E]]
; CHECK-NEXT:  [[R:%.*]] = sub i32 [[D]], [[F]]
; CHECK-NEXT:  ret i32 [[R]]
define i32 @basic(ptr %0) {
  %end = getelementptr inbounds i8, ptr %0, i64 12
  br label %h
h:
  %p = phi ptr [ %0, %1 ], [ %q, %b ]
  %y = phi i32 [ 2, %1 ], [ %z, %b ]
  %x = phi i32 [ 1, %1 ], [ %y, %b ]
  %l = load i32, ptr %p
  %z = xor i32 %x, %l
  %p2 = getelementptr inbounds i8, ptr %p, i64 4
  br label %b
b:
  %q = phi ptr [ %p2, %h ]
  %c = icmp eq ptr %q, %end
  br i1 %c, label %e, label %h
e:
  %r = sub i32 %y, %z
  ret i32 %r
}

; Another exit stays. The values used after it get a phi, %i2 not for the last
; iteration. The branch at the bottom is not a loop any more.
; CHECK-LABEL: @exits
; CHECK-NEXT:  [[T0:%.*]] = call i1 @test(i32 %0)
; CHECK-NEXT:  br i1 [[T0]], label %[[M:.*]], label %[[F:.*]]{{$}}
; CHECK:       [[F]]:
; CHECK-NEXT:  [[I2:%.*]] = phi i32 [ 2, %[[M]] ], [ 1, %1 ]
; CHECK-NEXT:  [[V:%.*]] = phi i32 [ [[V1:%.*]], %[[M]] ], [ %0, %1 ]
; CHECK-NEXT:  [[I:%.*]] = phi i32 [ 1, %[[M]] ], [ 0, %1 ]
; CHECK-NEXT:  call void @use(i32 [[I2]])
; CHECK-NEXT:  br label %[[E:.*]]
; CHECK:       [[E]]:
; CHECK-NEXT:  [[R:%.*]] = phi i32 [ [[V2:%.*]], %[[L:.*]] ], [ [[V]], %[[F]] ]
; CHECK-NEXT:  [[W:%.*]] = phi i32 [ 7, %[[L]] ], [ [[I]], %[[F]] ]
; CHECK-NEXT:  call void @use(i32 [[W]])
; CHECK-NEXT:  ret i32 [[R]]
; CHECK:       [[M]]:
; CHECK-NEXT:  [[V1]] = add i32 1, %0
; CHECK-NEXT:  [[T1:%.*]] = call i1 @test(i32 [[V1]])
; CHECK-NEXT:  br i1 [[T1]], label %[[L]], label %[[F]]
; CHECK:       [[L]]:
; CHECK-NEXT:  [[V2]] = add i32 2, %0
define i32 @exits(i32 %0) {
  br label %h
h:
  %i = phi i32 [ 0, %1 ], [ %i2, %b ]
  %v = add i32 %i, %0
  %c = icmp eq i32 %i, 2
  br i1 %c, label %e, label %b
b:
  %t = call i1 @test(i32 %v)
  %i2 = add i32 %i, 1
  br i1 %t, label %h, label %f, !llvm.loop !0
f:
  call void @use(i32 %i2)
  br label %e
e:
  %w = phi i32 [ 7, %h ], [ %i, %f ]
  call void @use(i32 %w)
  ret i32 %v
}

; The inner loop first, then the one around it.
; CHECK-LABEL: @nest
; CHECK-NEXT:  call void @use(i32 0)
; CHECK-NEXT:  call void @use(i32 1)
; CHECK-NEXT:  call void @use(i32 2)
; CHECK-NEXT:  call void @use(i32 3)
; CHECK-NEXT:  ret void
define void @nest() {
  br label %o
o:
  %i = phi i32 [ 0, %0 ], [ %i2, %l ]
  %m = mul i32 %i, 2
  br label %h
h:
  %j = phi i32 [ 0, %o ], [ %j2, %h ]
  %k = add i32 %m, %j
  call void @use(i32 %k)
  %j2 = add i32 %j, 1
  %c = icmp ult i32 %j2, 2
  br i1 %c, label %h, label %l
l:
  %i2 = add i32 %i, 1
  %d = icmp ult i32 %i2, 2
  br i1 %d, label %o, label %e
e:
  ret void
}

; An inner loop that stays is copied with its phi. The case that a constant
; selects is the only one left; two of them lead to the same block.
; CHECK-LABEL: @inner
; CHECK-NEXT:  br label %[[H0:.*]]
; CHECK:       [[H0]]:
; CHECK-NEXT:  [[J0:%.*]] = phi i32 [ 5, %1 ], [ [[K0:%.*]], %[[H0]] ]
; CHECK-NEXT:  [[K0]] = add i32 [[J0]], 1
; CHECK:       br i1 {{.*}}, label %[[H0]], label %[[H1:.*]]
; CHECK:       [[H1]]:
; CHECK-NEXT:  [[J1:%.*]] = phi i32 [ 6, %[[H0]] ], [ [[K1:%.*]], %[[H1]] ]
; CHECK-NEXT:  [[K1]] = add i32 [[J1]], 2
; CHECK:       br i1 {{.*}}, label %[[H1]], label %[[H2:.*]]
; CHECK:       [[H2]]:
; CHECK-NEXT:  phi i32 [ 7, %[[H1]] ], [ {{.*}}, %[[H2]] ]
; CHECK:       ret void
define void @inner(i32 %0) {
  br label %o
o:
  %i = phi i32 [ 1, %1 ], [ %i2, %l ]
  switch i32 %i, label %d [ i32 1, label %a
                            i32 2, label %b
                            i32 4, label %b ]
a:
  br label %h
b:
  %x = phi i32 [ 6, %o ], [ 6, %o ]
  br label %h
d:
  br label %h
h:
  %j = phi i32 [ 5, %a ], [ %x, %b ], [ 7, %d ], [ %k, %h ]
  %k = add i32 %j, %i
  call void @use(i32 %k)
  %c = icmp ult i32 %k, %0
  br i1 %c, label %h, label %l
l:
  %i2 = add i32 %i, 1
  %t = icmp ult i32 %i2, 4
  br i1 %t, label %o, label %e
e:
  ret void
}

; The second loop uses a value of the first one. %w folds to %v, which nothing
; else uses there. The switch on the unknown %0 has two edges to one block.
; CHECK-LABEL: @siblings
; CHECK:       phi i32 [ 11, {{.*}} ], [ 10, {{.*}} ], [ 10, {{.*}} ]
; CHECK:       [[P:%.*]] = phi i32 [ 11, {{.*}} ], [ 10, {{.*}} ], [ 10, {{.*}} ]
; CHECK-NEXT:  [[V:%.*]] = add i32 [[P]], 2
; CHECK-NEXT:  call void @use(i32 [[P]])
; CHECK-NEXT:  [[X:%.*]] = zext i32 [[V]] to i64
; CHECK-NEXT:  call void @use64(i64 [[X]])
; CHECK-NEXT:  ret i32 [[V]]
define i32 @siblings(i32 %0) {
  br label %h
h:
  %i = phi i32 [ 0, %1 ], [ %i2, %j ]
  switch i32 %0, label %a [ i32 1, label %j
                            i32 2, label %j ]
a:
  br label %j
j:
  %s = phi i32 [ 11, %a ], [ 10, %h ], [ 10, %h ]
  %v = add i32 %s, %i
  call void @use(i32 %s)
  %x = zext i32 %v to i64
  %i2 = add i32 %i, 2
  %c = icmp ult i32 %i2, 4
  br i1 %c, label %h, label %g
g:
  %k = phi i32 [ 0, %j ], [ %k2, %g ]
  %w = trunc i64 %x to i32
  call void @use64(i64 %x)
  %k2 = add i32 %k, 1
  %d = icmp ult i32 %k2, 1
  br i1 %d, label %g, label %e
e:
  ret i32 %w
}

; Both exits of an invoke.
; CHECK-LABEL: @invoke
; CHECK-NEXT:  invoke void @use(i32 0)
; CHECK:       [[P:%.*]] = phi i32 [ 1, {{.*}} ], [ 0, {{.*}} ]
; CHECK-NEXT:  landingpad
; CHECK:       call void @use(i32 [[P]])
; CHECK:       invoke void @use(i32 1)
; CHECK:       ret void
define void @invoke() personality ptr @__gxx_personality_v0 {
  br label %h
h:
  %i = phi i32 [ 0, %0 ], [ %i2, %n ]
  invoke void @use(i32 %i) to label %n unwind label %u
n:
  %i2 = add i32 %i, 1
  %c = icmp ult i32 %i2, 2
  br i1 %c, label %h, label %e
u:
  %l = landingpad { ptr, i32 } cleanup
  call void @use(i32 %i)
  resume { ptr, i32 } %l
e:
  ret void
}

; The invoke may not be copied.
; CHECK-LABEL: @invoke_once
; CHECK:       invoke void @once()
; CHECK-NOT:   invoke
; CHECK:       ret void
define void @invoke_once() personality ptr @__gxx_personality_v0 {
  br label %h
h:
  %i = phi i32 [ 0, %0 ], [ %i2, %n ]
  invoke void @once() to label %n unwind label %u
n:
  %i2 = add i32 %i, 1
  %c = icmp ult i32 %i2, 2
  br i1 %c, label %h, label %e
u:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
e:
  ret void
}

; These stay: an unknown bound, a call that may not be copied, a test that folds
; in some iterations, 60 calls, no end.
; CHECK-LABEL: @stay
; CHECK-COUNT-6: phi i32
define void @stay(i32 %0) {
  br label %a
a:
  %i = phi i32 [ 0, %1 ], [ %i2, %a ]
  %i2 = add i32 %i, 1
  call void @use(i32 %i)
  %c = icmp ult i32 %i2, %0
  br i1 %c, label %a, label %b
b:
  %j = phi i32 [ 0, %a ], [ %j2, %b ]
  %j2 = add i32 %j, 1
  call void @once()
  %d = icmp ult i32 %j2, 2
  br i1 %d, label %b, label %x
x:
  %k = phi i32 [ 1, %b ], [ %k2, %x ]
  %o = phi i32 [ 2, %b ], [ %o2, %x ]
  %k2 = call i32 @next(i32 %k)
  %o2 = add i32 %o, -1
  %t = mul i32 %o, %k
  %u = icmp ne i32 %t, 0
  br i1 %u, label %x, label %z
z:
  %m = phi i32 [ 0, %x ], [ %m2, %z ]
  %m2 = add i32 %m, 1
  call void @use(i32 %m)
  %e = icmp ult i32 %m2, 60
  br i1 %e, label %z, label %w
w:
  %n = phi i32 [ 0, %z ], [ %n2, %w ]
  %n2 = add i32 %n, 2
  %f = icmp ne i32 %n2, 1
  br i1 %f, label %w, label %g
g:
  ret void
}
declare i32 @next(i32)

!0 = distinct !{!0, !1}
!1 = !{!"llvm.loop.mustprogress"}

; The first loop never reaches the inner one, which is unrolled before it.
; CHECK-LABEL: @cut_off
; CHECK-NEXT:    ret void
define void @cut_off() {
  br label %first
first:
  br i1 false, label %exit, label %done
exit:
  br i1 false, label %first, label %outer
outer:
  %i = phi i32 [ 0, %exit ], [ %j, %outer_latch ]
  br label %inner
inner:
  %j = phi i32 [ 0, %outer ], [ 1, %inner ]
  br i1 false, label %inner, label %outer_latch
outer_latch:
  br label %outer
done:
  ret void
}

; The first iteration skips one entry of the irreducible loop inside, but the
; other one leads there.
; CHECK-LABEL: @irreducible
; CHECK:         phi i32 [ 0, %{{.*}} ], [ [[J:%.*]], %{{.*}} ]
; CHECK:         [[J]] = add i32
define void @irreducible() {
  br label %h
h:
  %i = phi i32 [ 0, %0 ], [ %j, %latch ]
  %c = icmp ne i32 %i, 9
  br i1 %c, label %b, label %a
a:
  call void @use(i32 1)
  br label %b
b:
  %t = call i1 @test(i32 %i)
  br i1 %t, label %a, label %latch
latch:
  %j = add i32 %i, 1
  %d = icmp ne i32 %j, 2
  br i1 %d, label %h, label %exit
exit:
  ret void
}

; A loop that never exits and has nothing to copy stays.
; CHECK-LABEL: @endless
; CHECK:         br label %1
; CHECK:       1:
; CHECK-NEXT:    br label %1
define void @endless() {
  br label %loop
loop:
  br i1 true, label %loop, label %exit
exit:
  ret void
}

; The test depends on constant data.
; CHECK-LABEL: @length
; CHECK-NEXT:    ret i64 3
; CHECK-LABEL: @length_of_variable
; CHECK:         icmp
@text = constant [4 x i8] c"abc\00"
@variable = global [4 x i8] c"abc\00"
define i64 @length() {
  br label %loop
loop:
  %i = phi i64 [ 0, %0 ], [ %j, %loop ]
  %j = add i64 %i, 1
  %p = getelementptr i8, ptr @text, i64 %j
  %c = load i8, ptr %p
  %d = icmp eq i8 %c, 0
  br i1 %d, label %exit, label %loop
exit:
  ret i64 %j
}
define i64 @length_of_variable() {
  br label %loop
loop:
  %i = phi i64 [ 0, %0 ], [ %j, %loop ]
  %j = add i64 %i, 1
  %p = getelementptr i8, ptr @variable, i64 %j
  %c = load i8, ptr %p
  %d = icmp eq i8 %c, 0
  br i1 %d, label %exit, label %loop
exit:
  ret i64 %j
}

; Only the add and the store count of 8 iterations with 24 ops: the others are casts,
; or equal in all iterations.
; CHECK-LABEL: @free_copies
; CHECK-COUNT-8: store volatile
; CHECK-NOT:     br i1
; CHECK-LABEL: @equal_copies
; CHECK-COUNT-8: store volatile
; CHECK-NOT:     br i1
define void @free_copies(ptr %p, i16 %t0) {
  br label %loop
loop:
  %i = phi i64 [ 0, %0 ], [ %j, %loop ]
  %a0 = load volatile i16, ptr %p
  %b0 = sext i16 %a0 to i17  %d0 = zext i17 %b0 to i64
  %b1 = sext i16 %a0 to i18  %d1 = zext i18 %b1 to i64
  %b2 = sext i16 %a0 to i19  %d2 = zext i19 %b2 to i64
  %b3 = sext i16 %a0 to i20  %d3 = zext i20 %b3 to i64
  %b4 = sext i16 %a0 to i21  %d4 = zext i21 %b4 to i64
  %b5 = sext i16 %a0 to i22  %d5 = zext i22 %b5 to i64
  %b6 = sext i16 %a0 to i23  %d6 = zext i23 %b6 to i64
  %b7 = sext i16 %a0 to i24  %d7 = zext i24 %b7 to i64
  %b8 = sext i16 %a0 to i25  %d8 = zext i25 %b8 to i64
  %b9 = sext i16 %a0 to i26  %d9 = zext i26 %b9 to i64
  %a10 = zext i16 %a0 to i64
  %s = add i64 %a10, %i
  store volatile i64 %s, ptr %p
  %j = add i64 %i, 1
  %c = icmp eq i64 %j, 8
  br i1 %c, label %exit, label %loop
exit:
  ret void
}
define void @equal_copies(ptr %p, i64 %x0) {
  br label %loop
loop:
  %i = phi i64 [ 0, %0 ], [ %j, %loop ]
  %x1 = mul i64 %x0, %x0  %x2 = xor i64 %x1, %x0
  %x3 = mul i64 %x2, %x0  %x4 = xor i64 %x3, %x0
  %x5 = mul i64 %x4, %x0  %x6 = xor i64 %x5, %x0
  %x7 = mul i64 %x6, %x0  %x8 = xor i64 %x7, %x0
  %x9 = mul i64 %x8, %x0  %x10 = xor i64 %x9, %x0
  %x11 = mul i64 %x10, %x0  %x12 = xor i64 %x11, %x0
  %x13 = mul i64 %x12, %x0  %x14 = xor i64 %x13, %x0
  %x15 = mul i64 %x14, %x0  %x16 = xor i64 %x15, %x0
  %x17 = mul i64 %x16, %x0  %x18 = xor i64 %x17, %x0
  %x19 = mul i64 %x18, %x0  %x20 = xor i64 %x19, %x0
  %s = add i64 %x20, %i
  store volatile i64 %s, ptr %p
  %j = add i64 %i, 1
  %c = icmp eq i64 %j, 8
  br i1 %c, label %exit, label %loop
exit:
  ret void
}

; Equal stores are not merged: 160 would be left.
; CHECK-LABEL: @equal_stores
; CHECK-COUNT-20: store volatile
; CHECK-NOT:     store volatile
define void @equal_stores(ptr %p) {
  br label %loop
loop:
  %i = phi i64 [ 0, %0 ], [ %j, %loop ]
  store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p
  store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p
  store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p
  store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p store volatile i8 0, ptr %p
  %j = add i64 %i, 1
  %c = icmp eq i64 %j, 8
  br i1 %c, label %exit, label %loop
exit:
  ret void
}

; With optsize, a loop is unrolled only if that leaves no more ops: not 8 calls, but one.
; CHECK-LABEL: @optimize_size(
; CHECK:         phi i32
; CHECK:         call void @use(i32
; CHECK:         br i1
; CHECK-NOT:     phi
; CHECK:         call void @use(i32 0)
; CHECK-NEXT:    ret void
define void @optimize_size() optsize {
  br label %a
a:
  %i = phi i32 [ 0, %0 ], [ %i2, %a ]
  call void @use(i32 %i)
  %i2 = add i32 %i, 1
  %c = icmp ult i32 %i2, 8
  br i1 %c, label %a, label %b
b:
  %j = phi i32 [ 0, %a ], [ %j2, %b ]
  call void @use(i32 %j)
  %j2 = add i32 %j, 1
  %d = icmp ult i32 %j2, 1
  br i1 %d, label %b, label %e
e:
  ret void
}

; Copies of stores, stored addresses and calls gain little: at most 40 of them, or as many as the loop has ops.
; CHECK-LABEL: @stored_addresses_39(
; CHECK-NOT:     phi
; CHECK-LABEL: @stored_addresses_42(
; CHECK:         phi i64
; CHECK-LABEL: @calls_10(
; CHECK-NOT:     phi
; CHECK-LABEL: @calls_11(
; CHECK:         phi i64
; CHECK-LABEL: @loads_and_stores_90(
; CHECK-NOT:     phi
; CHECK-LABEL: @end_of_limits(
define void @stored_addresses_39(ptr %p, i64 %v) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %a = getelementptr [2 x ptr], ptr %p, i64 %i
  store ptr %a, ptr %a
  %b = getelementptr i8, ptr %a, i64 8
  store ptr %a, ptr %b
  %i1 = add i64 %i, 1
  %c = icmp ne i64 %i1, 13
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
define void @stored_addresses_42(ptr %p, i64 %v) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %a = getelementptr [2 x ptr], ptr %p, i64 %i
  store ptr %a, ptr %a
  %b = getelementptr i8, ptr %a, i64 8
  store ptr %a, ptr %b
  %i1 = add i64 %i, 1
  %c = icmp ne i64 %i1, 14
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
define void @calls_10(ptr %p, i64 %v) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  call void @unroll_sink(i64 %i, i64 %v)
  %i1 = add i64 %i, 1
  %c = icmp ne i64 %i1, 10
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
define void @calls_11(ptr %p, i64 %v) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  call void @unroll_sink(i64 %i, i64 %v)
  %i1 = add i64 %i, 1
  %c = icmp ne i64 %i1, 11
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
define void @loads_and_stores_90(ptr %p, i64 %v) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %a = getelementptr i64, ptr %p, i64 %i
  %l = load i64, ptr %a
  %s = xor i64 %l, %v
  store i64 %s, ptr %a
  %i1 = add i64 %i, 1
  %c = icmp ne i64 %i1, 30
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
define void @end_of_limits() {
  ret void
}
declare void @unroll_sink(i64, i64)
