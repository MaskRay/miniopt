; RUN: miniopt -verify -passes=switch-to-lookup -S %s -o - | FileCheck %s

; Each array is a variable once, in the order of the functions.
; CHECK:      @0 = private unnamed_addr constant [13 x i8] c"\00\FF\FF\FF\01\FF\02\FF\FF\FF\03\FF\04", align 1
; CHECK-NEXT: @1 = private unnamed_addr constant [10 x i8] c"\F4\01\F8\FF0u|\FC\07\00", align 2
; CHECK-NEXT: @2 = private unnamed_addr constant [32 x i8] c"\00\00\00\00\00\00\F0?\00\00\00\00\00\00\04@\00\00\00\00\00\00\00\80\00\00\00\00\00\00\22@", align 8
; CHECK-NOT:  = private

; The default is between the cases, too.
; CHECK-LABEL: @array(
; CHECK-NEXT:    [[I:%.*]] = add i32 %0, -7
; CHECK-NEXT:    [[C:%.*]] = icmp ult i32 [[I]], 13
; CHECK-NEXT:    br i1 [[C]], label %[[L:.*]], label %[[E:.*]]
; CHECK:       [[E]]:
; CHECK-NEXT:    [[R:%.*]] = phi i32 [ 255, %1 ], [ [[W:%.*]], %[[L]] ]
; CHECK-NEXT:    ret i32 [[R]]
; CHECK:       [[L]]:
; CHECK-NEXT:    [[J:%.*]] = zext i32 [[I]] to i64
; CHECK-NEXT:    [[P:%.*]] = getelementptr inbounds nuw i8, ptr @0, i64 [[J]]
; CHECK-NEXT:    [[V:%.*]] = load i8, ptr [[P]], align 1
; CHECK-NEXT:    [[W]] = zext i8 [[V]] to i32
; CHECK-NEXT:    br label %[[E]]
define i32 @array(i32 %0) {
  switch i32 %0, label %e [
    i32 7, label %a
    i32 11, label %b
    i32 13, label %c
    i32 17, label %d
    i32 19, label %f
  ]
a:
  br label %e
b:
  br label %e
c:
  br label %e
d:
  br label %e
f:
  br label %e
e:
  %r = phi i32 [ 255, %1 ], [ 0, %a ], [ 1, %b ], [ 2, %c ], [ 3, %d ], [ 4, %f ]
  ret i32 %r
}

; The same array again. Without a default there is no comparison.
; CHECK-LABEL: @same_array(
; CHECK-NEXT:    [[I:%.*]] = zext i32 %0 to i64
; CHECK-NEXT:    [[P:%.*]] = getelementptr inbounds nuw [2 x i8], ptr @1, i64 [[I]]
; CHECK-NEXT:    [[V:%.*]] = load i16, ptr [[P]], align 2
; CHECK-NEXT:    [[R:%.*]] = sext i16 [[V]] to i64
; CHECK:         add i32 %1, 2
; CHECK:         getelementptr inbounds nuw [2 x i8], ptr @1,
; CHECK-NEXT:    load i16
; CHECK-NEXT:    sext i16 {{.*}} to i64
define i64 @same_array(i32 %0, i32 %1) {
  switch i32 %0, label %u [
    i32 0, label %a
    i32 1, label %b
    i32 2, label %c
    i32 3, label %d
    i32 4, label %f
  ]
a:
  br label %e
b:
  br label %e
c:
  br label %e
d:
  br label %e
f:
  br label %e
u:
  unreachable
e:
  %r = phi i64 [ 500, %a ], [ -8, %b ], [ 30000, %c ], [ -900, %d ], [ 7, %f ]
  switch i32 %1, label %u [
    i32 -2, label %a1
    i32 -1, label %b1
    i32 0, label %c1
    i32 1, label %d1
    i32 2, label %f1
  ]
a1:
  br label %e1
b1:
  br label %e1
c1:
  br label %e1
d1:
  br label %e1
f1:
  br label %e1
e1:
  %s = phi i64 [ 500, %a1 ], [ -8, %b1 ], [ 30000, %c1 ], [ -900, %d1 ], [ 7, %f1 ]
  %t = add i64 %r, %s
  ret i64 %t
}

; A linear function, bits of a constant, bits with the least value added, a value that is the same for all cases, and a
; double. The default does something else, so the numbers between the cases, which are odd, lead there by a rotation.
; CHECK-LABEL: @forms(
; CHECK-NEXT:    [[I:%.*]] = add i32 %0, -2
; CHECK-NEXT:    [[L:%.*]] = lshr i32 [[I]], 1
; CHECK-NEXT:    [[H:%.*]] = shl i32 [[I]], 31
; CHECK-NEXT:    [[X:%.*]] = or i32 [[L]], [[H]]
; CHECK-NEXT:    icmp ult i32 [[X]], 4
; CHECK:         phi i32 [ [[V1:%.*]], %[[B:.*]] ], [ 0, %{{.*}} ]
; CHECK-NEXT:    phi i8 [ [[V2:%.*]], %[[B]] ], [ 1, %{{.*}} ]
; CHECK-NEXT:    phi i32 [ [[V3:%.*]], %[[B]] ], [ 2, %{{.*}} ]
; CHECK-NEXT:    phi ptr [ %1, %[[B]] ], [ null, %{{.*}} ]
; CHECK-NEXT:    phi double [ [[V4:%.*]], %[[B]] ], [ 0.000000e+00, %{{.*}} ]
; CHECK:       [[B]]:
; CHECK-NEXT:    [[Y:%.*]] = zext i32 [[X]] to i64
; CHECK-NEXT:    [[M:%.*]] = mul i32 {{.*}}, -7
; CHECK-NEXT:    [[V1]] = add i32 [[M]], 5
; CHECK-NEXT:    [[S:%.*]] = mul i64 [[Y]], 3
; CHECK-NEXT:    [[K:%.*]] = lshr i64 2099, [[S]]
; CHECK-NEXT:    [[N:%.*]] = and i64 [[K]], 7
; CHECK-NEXT:    [[V2]] = trunc i64 [[N]] to i8
; CHECK-NEXT:    [[T:%.*]] = shl i64 [[Y]], 2
; CHECK-NEXT:    [[O:%.*]] = lshr i64 3848, [[T]]
; CHECK-NEXT:    [[Q:%.*]] = and i64 [[O]], 15
; CHECK-NEXT:    [[Z:%.*]] = trunc i64 [[Q]] to i32
; CHECK-NEXT:    [[V3]] = add i32 [[Z]], -7
; CHECK-NEXT:    [[P:%.*]] = getelementptr inbounds nuw [8 x i8], ptr @2, i64 [[Y]]
; CHECK-NEXT:    [[V4]] = load double, ptr [[P]], align 8
define void @forms(i32 %0, ptr %1, ptr %2) {
  switch i32 %0, label %other [
    i32 2, label %a
    i32 4, label %b
    i32 6, label %c
    i32 8, label %d
  ]
a:
  br label %e
b:
  br label %e
c:
  br label %e
d:
  br label %e
other:
  call void @g()
  br label %e
e:
  %v1 = phi i32 [ 5, %a ], [ -2, %b ], [ -9, %c ], [ -16, %d ], [ 0, %other ]
  %v2 = phi i8 [ 3, %a ], [ 6, %b ], [ 0, %c ], [ 4, %d ], [ 1, %other ]
  %v3 = phi i32 [ 1, %a ], [ -7, %b ], [ 8, %c ], [ -7, %d ], [ 2, %other ]
  %v4 = phi ptr [ %1, %a ], [ %1, %b ], [ %1, %c ], [ %1, %d ], [ null, %other ]
  %v5 = phi double [ 1.0, %a ], [ 2.5, %b ], [ -0.0, %c ], [ 9.0, %d ], [ 0.0, %other ]
  store volatile i32 %v1, ptr %2
  store volatile i8 %v2, ptr %2
  store volatile i32 %v3, ptr %2
  store volatile ptr %v4, ptr %2
  store volatile double %v5, ptr %2
  ret void
}
declare void @g()

; %x has four values. With one for the default, the constant has all.
; CHECK-LABEL: @all_values(
; CHECK-NEXT:    [[X:%.*]] = and i32 %0, 3
; CHECK-NEXT:    [[I:%.*]] = zext i32 [[X]] to i64
; CHECK-NOT:     icmp
; CHECK:         ret i32
define i32 @all_values(i32 %0) {
  %x = and i32 %0, 3
  switch i32 %x, label %d [
    i32 0, label %a
    i32 1, label %b
    i32 2, label %c
  ]
a:
  br label %e
b:
  br label %e
c:
  br label %e
d:
  br label %e
e:
  %r = phi i32 [ 9, %a ], [ 3, %b ], [ 12, %c ], [ 4, %d ]
  ret i32 %r
}

; %x may be 4, for which there is no case.
; CHECK-LABEL: @one_value_more(
; CHECK:         icmp ult i32 {{.*}}, 4
define i32 @one_value_more(i32 %0) {
  %x = and i32 %0, 4
  switch i32 %x, label %d [
    i32 0, label %a
    i32 1, label %b
    i32 2, label %c
    i32 3, label %a
  ]
a:
  br label %e
b:
  br label %e
c:
  br label %e
d:
  call void @g()
  br label %e
e:
  %r = phi i32 [ 9, %a ], [ 3, %b ], [ 12, %c ], [ 4, %d ]
  ret i32 %r
}

; A default that does something else and numbers between the cases, cases that are too far apart, addresses, a value that
; is not constant, and two cases.
; CHECK-LABEL: @not_lookups(
; CHECK-COUNT-5: switch i32
; CHECK:         ret void
define void @not_lookups(i32 %0, ptr %1) {
  switch i32 %0, label %other [
    i32 0, label %a
    i32 1, label %b
    i32 3, label %c
  ]
a:
  br label %e
b:
  br label %e
c:
  br label %e
other:
  call void @g()
  br label %e
e:
  %v = phi i32 [ 5, %a ], [ -2, %b ], [ -9, %c ], [ 0, %other ]
  store volatile i32 %v, ptr %1
  switch i32 %0, label %e1 [
    i32 0, label %a1
    i32 50, label %b1
    i32 101, label %c1
  ]
a1:
  br label %e1
b1:
  br label %e1
c1:
  br label %e1
e1:
  %v1 = phi i32 [ 5, %a1 ], [ -2, %b1 ], [ -9, %c1 ], [ 0, %e ]
  store volatile i32 %v1, ptr %1
  switch i32 %0, label %e2 [
    i32 0, label %a2
    i32 1, label %b2
    i32 2, label %c2
  ]
a2:
  br label %e2
b2:
  br label %e2
c2:
  br label %e2
e2:
  %v2 = phi ptr [ @g, %a2 ], [ @not_lookups, %b2 ], [ null, %c2 ], [ null, %e1 ]
  store volatile ptr %v2, ptr %1
  switch i32 %0, label %e3 [
    i32 0, label %a3
    i32 1, label %b3
    i32 2, label %c3
  ]
a3:
  br label %e3
b3:
  br label %e3
c3:
  br label %e3
e3:
  %v3 = phi i32 [ 0, %a3 ], [ %0, %b3 ], [ 1, %c3 ], [ 2, %e2 ]
  store volatile i32 %v3, ptr %1
  switch i32 %0, label %e4 [
    i32 0, label %a4
    i32 1, label %b4
  ]
a4:
  br label %e4
b4:
  br label %e4
e4:
  %v4 = phi i32 [ 0, %a4 ], [ 7, %b4 ], [ 2, %e3 ]
  store volatile i32 %v4, ptr %1
  ret void
}

; CHECK-LABEL: @no_jump_tables(
; CHECK-NEXT:    switch i32
define i32 @no_jump_tables(i32 %0) "no-jump-tables"="true" {
  switch i32 %0, label %e [
    i32 0, label %a
    i32 1, label %b
    i32 2, label %c
  ]
a:
  br label %e
b:
  br label %e
c:
  br label %e
e:
  %r = phi i32 [ 0, %1 ], [ 9, %a ], [ 3, %b ], [ 12, %c ]
  ret i32 %r
}

; A chain of branches on %0 == constant. The first test with 11 decides, and selects in the last block have more cases.
; CHECK-LABEL: @chain(
; CHECK-NEXT:    [[I:%.*]] = add i32 %0, -7
; CHECK-NEXT:    [[C:%.*]] = icmp ult i32 [[I]], 13
; CHECK-NEXT:    br i1 [[C]], label %[[L:.*]], label %[[T:.*]]
; CHECK:       [[T]]:
; CHECK-NEXT:    br label %[[E:.*]]
; CHECK:       [[E]]:
; CHECK-NEXT:    phi i32 [ [[W:%.*]], %[[L]] ], [ 255, %[[T]] ]
; CHECK:         getelementptr inbounds nuw i8, ptr @0,
; CHECK-NEXT:    [[V:%.*]] = load i8
; CHECK-NEXT:    [[W]] = zext i8 [[V]] to i32
define i32 @chain(i32 %0) {
  %a = icmp eq i32 %0, 7
  br i1 %a, label %e, label %b1
b1:
  %b = icmp ne i32 %0, 11
  br i1 %b, label %b2, label %e
b2:
  %c = icmp eq i32 %0, 11
  br i1 %c, label %e, label %b3
b3:
  %d = icmp eq i32 %0, 13
  br i1 %d, label %e, label %b4
b4:
  %t1 = icmp eq i32 %0, 17
  %t2 = icmp ne i32 %0, 19
  %t3 = icmp eq i32 %0, 13
  %s3 = select i1 %t3, i32 77, i32 255
  %s2 = select i1 %t2, i32 %s3, i32 4
  %s1 = select i1 %t1, i32 3, i32 %s2
  br label %e
e:
  %p = phi i32 [ 0, %1 ], [ 1, %b1 ], [ 99, %b2 ], [ 2, %b3 ], [ %s1, %b4 ]
  ret i32 %p
}

; The last block has an effect, so only numbers with a branch use the lookup.
; CHECK-LABEL: @chain_and_call(
; CHECK-NEXT:    [[C:%.*]] = icmp ult i32 %0, 3
; CHECK-NEXT:    br i1 [[C]], label %{{.*}}, label %[[T:.*]]
; CHECK:       [[T]]:
; CHECK-NEXT:    call void @g()
; CHECK-NEXT:    icmp eq i32 %0, 3
define i32 @chain_and_call(i32 %0) {
  %a = icmp eq i32 %0, 0
  br i1 %a, label %e, label %b1
b1:
  %b = icmp eq i32 %0, 1
  br i1 %b, label %e, label %b2
b2:
  %c = icmp eq i32 %0, 2
  br i1 %c, label %e, label %b3
b3:
  call void @g()
  %d = icmp eq i32 %0, 3
  %s = select i1 %d, i32 8, i32 255
  br label %e
e:
  %p = phi i32 [ 20, %1 ], [ 1, %b1 ], [ 9, %b2 ], [ %s, %b3 ]
  ret i32 %p
}

; Another variable, a value that is used elsewhere, an op in the chain, and known probabilities.
; CHECK-LABEL: @not_chains(
; CHECK-COUNT-10: icmp eq i32
define i32 @not_chains(i32 %0, i32 %1, ptr %2) {
  %a = icmp eq i32 %0, 0
  br i1 %a, label %e, label %b1
b1:
  %b = icmp eq i32 %0, 1
  br i1 %b, label %e, label %b2
b2:
  %c = icmp eq i32 %1, 2
  br i1 %c, label %e, label %b3
b3:
  %d = icmp eq i32 %1, 3
  br i1 %d, label %e, label %b4
b4:
  br label %e
e:
  %p = phi i32 [ 20, %3 ], [ 1, %b1 ], [ 9, %b2 ], [ 5, %b3 ], [ 7, %b4 ]
  %a1 = icmp eq i32 %0, 0
  br i1 %a1, label %e1, label %c1
c1:
  %b1x = icmp eq i32 %0, 1
  store volatile i1 %b1x, ptr %2
  br i1 %b1x, label %e1, label %c2
c2:
  %c1x = icmp eq i32 %0, 2
  br i1 %c1x, label %e1, label %c3
c3:
  br label %e1
e1:
  %p1 = phi i32 [ 20, %e ], [ 1, %c1 ], [ 9, %c2 ], [ 5, %c3 ]
  %a2 = icmp eq i32 %0, 0
  br i1 %a2, label %e2, label %d1, !prof !0
d1:
  %b2x = icmp eq i32 %0, 1
  br i1 %b2x, label %e2, label %d2, !prof !0
d2:
  %c2x = icmp eq i32 %0, 2
  br i1 %c2x, label %e2, label %d3, !prof !0
d3:
  br label %e2
e2:
  %p2 = phi i32 [ 20, %e1 ], [ 1, %d1 ], [ 9, %d2 ], [ 5, %d3 ]
  %q = add i32 %p, %p1
  %q1 = add i32 %q, %p2
  ret i32 %q1
}
!0 = !{!"branch_weights", i32 1, i32 1000}
