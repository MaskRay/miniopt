; RUN: miniopt -verify -passes=instcombine -S %s -o - | FileCheck %s
; The writer makes a comparison and a select of each minimum and maximum.

declare i32 @llvm.smin.i32(i32, i32)
declare i32 @llvm.smax.i32(i32, i32)
declare i32 @llvm.umin.i32(i32, i32)
declare i32 @llvm.umax.i32(i32, i32)
declare <4 x i32> @llvm.umin.v4i32(<4 x i32>, <4 x i32>)
declare void @use(i32)
declare void @use1(i1)

; All ways to write smin (%0, %1), and umax (%0, %1).
; CHECK-LABEL: @from_select(
; CHECK-COUNT-4: icmp slt i32 %{{0, %1|1, %0}}
; CHECK-COUNT-2: icmp ugt i32 %0, %1
; CHECK-NOT:     icmp
; CHECK:         ret void
define void @from_select(i32 %0, i32 %1) {
  %c1 = icmp slt i32 %0, %1
  %a1 = select i1 %c1, i32 %0, i32 %1
  call void @use(i32 %a1)
  %c2 = icmp sge i32 %0, %1
  %a2 = select i1 %c2, i32 %1, i32 %0
  call void @use(i32 %a2)
  %c3 = icmp sgt i32 %1, %0
  %a3 = select i1 %c3, i32 %0, i32 %1
  call void @use(i32 %a3)
  %a4 = call i32 @llvm.smin.i32(i32 %0, i32 %1)
  call void @use(i32 %a4)
  %c5 = icmp ule i32 %0, %1
  %a5 = select i1 %c5, i32 %1, i32 %0
  call void @use(i32 %a5)
  %a6 = call i32 @llvm.umax.i32(i32 %0, i32 %1)
  call void @use(i32 %a6)
  ret void
}

; x < 10 ? x : 9, x > 5 ? x : 6, and x >= 0 ? x : -1. Then x < 10 ? x : 8, which is no minimum, and bounds that wrap.
; CHECK-LABEL: @next_constant(
; CHECK-NEXT:    [[A:%.*]] = icmp slt i32 %0, 9
; CHECK-NEXT:    select i1 [[A]], i32 %0, i32 9
; CHECK:         [[B:%.*]] = icmp ugt i32 %0, 6
; CHECK-NEXT:    select i1 [[B]], i32 %0, i32 6
; CHECK:         [[C:%.*]] = icmp sgt i32 %0, -1
; CHECK-NEXT:    select i1 [[C]], i32 %0, i32 -1
; CHECK:         [[D:%.*]] = icmp slt i32 %0, 10
; CHECK-NEXT:    select i1 [[D]], i32 %0, i32 8
; CHECK:         icmp ne i32 %0, -1
; CHECK-NEXT:    select i1 {{.*}}, i32 %0, i32 0
define void @next_constant(i32 %0) {
  %c1 = icmp slt i32 %0, 10
  %a1 = select i1 %c1, i32 %0, i32 9
  call void @use(i32 %a1)
  %c2 = icmp ugt i32 %0, 5
  %a2 = select i1 %c2, i32 %0, i32 6
  call void @use(i32 %a2)
  %c3 = icmp sge i32 %0, 0
  %a3 = select i1 %c3, i32 %0, i32 -1
  call void @use(i32 %a3)
  %c4 = icmp slt i32 %0, 10
  %a4 = select i1 %c4, i32 %0, i32 8
  call void @use(i32 %a4)
  %c5 = icmp ult i32 %0, -1
  %a5 = select i1 %c5, i32 %0, i32 0
  call void @use(i32 %a5)
  ret void
}

; In the narrow type. The signed minimum of zero extended values is unsigned. 300 is no i8.
; CHECK-LABEL: @extended(
; CHECK-NEXT:    [[A:%.*]] = icmp ult i8 %0, %1
; CHECK-NEXT:    [[B:%.*]] = select i1 [[A]], i8 %0, i8 %1
; CHECK-NEXT:    zext i8 [[B]] to i32
; CHECK:         [[C:%.*]] = icmp sgt i8 %0, -5
; CHECK-NEXT:    [[D:%.*]] = select i1 [[C]], i8 %0, i8 -5
; CHECK-NEXT:    sext i8 [[D]] to i32
; CHECK:         icmp ugt i32 {{.*}}, 300
define void @extended(i8 %0, i8 %1, i32 %2) {
  %x = zext i8 %0 to i32
  %y = zext i8 %1 to i32
  %c = icmp slt i32 %x, %y
  %a = select i1 %c, i32 %x, i32 %y
  call void @use(i32 %a)
  %s = sext i8 %0 to i32
  %b = call i32 @llvm.smax.i32(i32 %s, i32 -5)
  call void @use(i32 %b)
  %z = zext i8 %1 to i32
  %w = add i32 %z, %2
  %v = call i32 @llvm.umax.i32(i32 %w, i32 300)
  call void @use(i32 %v)
  ret void
}

; A signed comparison of narrow values selects the sign extended ones, which is a minimum, and the zero extended ones,
; which is none.
; CHECK-LABEL: @extended_arms(
; CHECK:         [[A:%.*]] = icmp slt i8 %0, %1
; CHECK:         [[B:%.*]] = icmp slt i8 %0, %1
; CHECK-NEXT:    [[C:%.*]] = select i1 [[B]], i8 %0, i8 %1
; CHECK-NEXT:    sext i8 [[C]] to i32
; CHECK:         select i1 [[A]], i32 {{.*}}, i32
define void @extended_arms(i8 %0, i8 %1) {
  %c = icmp slt i8 %0, %1
  %x = sext i8 %0 to i32
  %y = sext i8 %1 to i32
  %a = select i1 %c, i32 %x, i32 %y
  call void @use(i32 %a)
  %z = zext i8 %0 to i32
  %w = zext i8 %1 to i32
  %b = select i1 %c, i32 %z, i32 %w
  call void @use(i32 %b)
  ret void
}

; min (x, x), a constant that always or never wins, min (min (x, y), y), max (min (x, y), y), two constants in both
; orders, a maximum above a minimum, and a mask.
; CHECK-LABEL: @simplified(
; CHECK-NEXT:    call void @use(i32 %0)
; CHECK-NEXT:    call void @use(i32 0)
; CHECK-NEXT:    call void @use(i32 %0)
; CHECK:         [[M:%.*]] = select i1 {{.*}}, i32 %0, i32 %1
; CHECK-NEXT:    call void @use(i32 [[M]])
; CHECK-NEXT:    call void @use(i32 %1)
; CHECK:         [[N:%.*]] = select i1 {{.*}}, i32 %0, i32 5
; CHECK-NEXT:    call void @use(i32 [[N]])
; CHECK:         icmp slt i32 %0, 5
; CHECK-NEXT:    [[O:%.*]] = select i1 {{.*}}, i32 %0, i32 5
; CHECK-NEXT:    call void @use(i32 [[O]])
; CHECK-NEXT:    call void @use(i32 9)
; CHECK:         [[K:%.*]] = and i32 %0, 7
; CHECK-NEXT:    call void @use(i32 [[K]])
; CHECK-NEXT:    ret void
define void @simplified(i32 %0, i32 %1) {
  %a = call i32 @llvm.smin.i32(i32 %0, i32 %0)
  call void @use(i32 %a)
  %b = call i32 @llvm.umin.i32(i32 %0, i32 0)
  call void @use(i32 %b)
  %c = call i32 @llvm.umin.i32(i32 -1, i32 %0)
  call void @use(i32 %c)
  %d = call i32 @llvm.smin.i32(i32 %0, i32 %1)
  %e = call i32 @llvm.smin.i32(i32 %1, i32 %d)
  call void @use(i32 %e)
  %f = call i32 @llvm.smax.i32(i32 %1, i32 %d)
  call void @use(i32 %f)
  %g = call i32 @llvm.smin.i32(i32 %0, i32 5)
  %h = call i32 @llvm.smin.i32(i32 %g, i32 9)
  call void @use(i32 %h)
  %i = call i32 @llvm.smin.i32(i32 %0, i32 9)
  %j = call i32 @llvm.smin.i32(i32 %i, i32 5)
  call void @use(i32 %j)
  %k = call i32 @llvm.smax.i32(i32 %g, i32 9)
  call void @use(i32 %k)
  %l = and i32 %0, 7
  %m = call i32 @llvm.umin.i32(i32 %l, i32 7)
  call void @use(i32 %m)
  ret void
}

; With m = smin (%0, 7): m < 9, m > 9, m < 5, m > 5, m == 7, m == 3, m == 9, and m <u 5, which stays.
; CHECK-LABEL: @compared(
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    [[A:%.*]] = icmp slt i32 %0, 5
; CHECK-NEXT:    call void @use1(i1 [[A]])
; CHECK-NEXT:    [[B:%.*]] = icmp sgt i32 %0, 5
; CHECK-NEXT:    call void @use1(i1 [[B]])
; CHECK-NEXT:    [[C:%.*]] = icmp sgt i32 %0, 6
; CHECK-NEXT:    call void @use1(i1 [[C]])
; CHECK-NEXT:    [[D:%.*]] = icmp eq i32 %0, 3
; CHECK-NEXT:    call void @use1(i1 [[D]])
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK:         [[M:%.*]] = select i1 {{.*}}, i32 %0, i32 7
; CHECK-NEXT:    icmp ult i32 [[M]], 5
define void @compared(i32 %0) {
  %m = call i32 @llvm.smin.i32(i32 %0, i32 7)
  %a = icmp slt i32 %m, 9
  call void @use1(i1 %a)
  %b = icmp sgt i32 %m, 9
  call void @use1(i1 %b)
  %c = icmp slt i32 %m, 5
  call void @use1(i1 %c)
  %d = icmp sgt i32 %m, 5
  call void @use1(i1 %d)
  %e = icmp eq i32 %m, 7
  call void @use1(i1 %e)
  %f = icmp eq i32 %m, 3
  call void @use1(i1 %f)
  %g = icmp eq i32 %m, 9
  call void @use1(i1 %g)
  %n = call i32 @llvm.smin.i32(i32 %0, i32 7)
  %h = icmp ult i32 %n, 5
  call void @use1(i1 %h)
  ret void
}

; The comparison is part of a maximum, and the same after it was folded to %0 > 0.
; CHECK-LABEL: @clamped(
; CHECK:         [[M:%.*]] = select i1 {{.*}}, i32 %0, i32 255
; CHECK-NEXT:    icmp sgt i32 [[M]], 0
; CHECK:         [[N:%.*]] = select i1 {{.*}}, i32 %0, i32 255
; CHECK-NEXT:    icmp sgt i32 [[N]], 0
define void @clamped(i32 %0) {
  %m = call i32 @llvm.smin.i32(i32 %0, i32 255)
  %c = icmp sgt i32 %m, 0
  %a = select i1 %c, i32 %m, i32 0
  call void @use(i32 %a)
  %n = call i32 @llvm.smin.i32(i32 %0, i32 255)
  %d = icmp sgt i32 %0, 0
  %b = select i1 %d, i32 %n, i32 0
  call void @use(i32 %b)
  ret void
}

; umax (%0, 1) is a test with 0. An intrinsic of vectors stays a call.
; CHECK-LABEL: @written(
; CHECK-NEXT:    [[A:%.*]] = icmp ne i32 %0, 0
; CHECK-NEXT:    select i1 [[A]], i32 %0, i32 1
; CHECK:         call <4 x i32> @llvm.umin.v4i32(
define <4 x i32> @written(i32 %0, <4 x i32> %1) {
  %a = call i32 @llvm.umax.i32(i32 %0, i32 1)
  call void @use(i32 %a)
  %b = call <4 x i32> @llvm.umin.v4i32(<4 x i32> %1, <4 x i32> splat (i32 7))
  ret <4 x i32> %b
}
