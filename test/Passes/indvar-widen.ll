; RUN: miniopt -verify -passes=indvar-widen -S %s -o - | FileCheck %s

declare void @use(i32)
declare void @use64(i64)

; The counter, its successor and values computed from both are wide; what the
; values are combined with is extended once, before the loop. Others get the low
; bits.
; CHECK-LABEL: @widen
; CHECK:         [[I:%.*]] = sext i32 %1 to i64
; CHECK-NEXT:    [[N:%.*]] = sext i32 %2 to i64
; CHECK-NEXT:    br label %[[LOOP:.*]]
; CHECK:       [[LOOP]]:
; CHECK-NEXT:    [[PHI:%.*]] = phi i64 [ [[I]], %3 ], [ [[NEXT:%.*]], %[[LOOP]] ]
; CHECK-NEXT:    [[MUL:%.*]] = mul nsw i64 [[N]], [[PHI]]
; CHECK-NEXT:    [[SUB:%.*]] = sub nsw i64 [[MUL]], [[PHI]]
; CHECK-NEXT:    [[LOWSUB:%.*]] = trunc nsw i64 [[SUB]] to i32
; CHECK-NEXT:    call void @use64(i64 [[SUB]])
; CHECK-NEXT:    call void @use(i32 [[LOWSUB]])
; CHECK-NEXT:    [[NEXT]] = add nsw i64 [[PHI]], -2
; CHECK-NEXT:    [[LOW:%.*]] = trunc nsw i64 [[NEXT]] to i32
; CHECK-NEXT:    call void @use64(i64 [[NEXT]])
; CHECK-NEXT:    icmp slt i32 [[LOW]], %2
; CHECK:         ret i32 [[LOW]]
define i32 @widen(ptr %0, i32 %1, i32 %2) {
  br label %loop
loop:
  %i = phi i32 [ %1, %3 ], [ %j, %loop ]
  %m = mul nsw i32 %2, %i
  %s = sub nsw i32 %m, %i
  %x = sext i32 %s to i64
  call void @use64(i64 %x)
  call void @use(i32 %s)
  %j = add nsw i32 %i, -2
  %y = zext nneg i32 %j to i64
  call void @use64(i64 %y)
  %c = icmp slt i32 %j, %2
  br i1 %c, label %exit, label %loop
exit:
  ret i32 %j
}

; A shl nsw of the counter is widened, but not a shl by the counter or one that may wrap.
; CHECK-LABEL: @shift
; CHECK:         [[N:%.*]] = sext i32 %1 to i64
; CHECK:         [[PHI:%.*]] = phi i64
; CHECK-NEXT:    [[LOW:%.*]] = trunc nsw i64 [[PHI]] to i32
; CHECK-NEXT:    [[A:%.*]] = shl nsw i64 [[PHI]], 2
; CHECK-NEXT:    call void @use64(i64 [[A]])
; CHECK-NEXT:    [[B:%.*]] = shl nsw i64 [[PHI]], [[N]]
; CHECK-NEXT:    call void @use64(i64 [[B]])
; CHECK-NEXT:    [[C:%.*]] = shl nsw i32 %1, [[LOW]]
; CHECK-NEXT:    [[CX:%.*]] = sext i32 [[C]] to i64
; CHECK-NEXT:    call void @use64(i64 [[CX]])
; CHECK-NEXT:    [[D:%.*]] = shl i32 [[LOW]], 2
; CHECK-NEXT:    [[DX:%.*]] = sext i32 [[D]] to i64
; CHECK-NEXT:    call void @use64(i64 [[DX]])
define void @shift(i1 %0, i32 %1) {
  br label %loop
loop:
  %i = phi i32 [ 0, %2 ], [ %j, %loop ]
  %a = shl nsw i32 %i, 2
  %ax = sext i32 %a to i64
  call void @use64(i64 %ax)
  %b = shl nsw i32 %i, %1
  %bx = sext i32 %b to i64
  call void @use64(i64 %bx)
  %c = shl nsw i32 %1, %i
  %cx = sext i32 %c to i64
  call void @use64(i64 %cx)
  %d = shl i32 %i, 2
  %dx = sext i32 %d to i64
  call void @use64(i64 %dx)
  %j = add nsw i32 %i, 1
  br i1 %0, label %exit, label %loop
exit:
  ret void
}

; An extension of the counter of the outer loop in the inner one goes too. The
; outer counter comes from the inner one.
; CHECK-LABEL: @nest
; CHECK:         [[OUTER:%.*]] = phi i64 [ 0, %1 ], [ [[NEXT:%.*]], %{{.*}} ]
; CHECK-NEXT:    br label %[[LOOP:.*]]
; CHECK:       [[LOOP]]:
; CHECK-NEXT:    [[INNER:%.*]] = phi i64 [ [[OUTER]], %{{.*}} ], [ [[STEP:%.*]], %[[LOOP]] ]
; CHECK-NEXT:    call void @use64(i64 [[INNER]])
; CHECK-NEXT:    [[STEP]] = add nsw i64 [[INNER]], 3
; CHECK-NEXT:    br i1
; CHECK:         [[NEXT]] = add nsw i64 [[OUTER]], 1
define void @nest(i1 %0) {
  br label %outer
outer:
  %i = phi i32 [ 0, %1 ], [ %k, %latch ]
  br label %inner
inner:
  %j = phi i32 [ %i, %outer ], [ %n, %inner ]
  %x = sext i32 %j to i64
  call void @use64(i64 %x)
  %n = add nsw i32 %j, 3
  br i1 %0, label %latch, label %inner
latch:
  %k = add nsw i32 %i, 1
  br i1 %0, label %exit, label %outer
exit:
  ret void
}
define void @outer_from_inner(i1 %0) {
  br label %outer
outer:
  %i = phi i32 [ 0, %1 ], [ %j, %inner ]
  br label %inner
inner:
  %j = phi i32 [ %i, %outer ], [ %n, %inner ]
  %x = sext i32 %j to i64
  call void @use64(i64 %x)
  %n = add nsw i32 %j, 3
  br i1 %0, label %outer, label %inner
}

; Comparisons with a constant and with another wide counter are wide, not those
; with other low bits.
; CHECK-LABEL: @compare
; CHECK:         [[I:%.*]] = phi i64 [ 0,
; CHECK-NEXT:    [[J:%.*]] = phi i64 [ 9,
; CHECK:         [[I1:%.*]] = add nsw i64 [[I]], 1
; CHECK-NEXT:    [[J1:%.*]] = add nsw i64 [[J]], -3
; CHECK-NEXT:    [[LOW:%.*]] = trunc nsw i64 [[J1]] to i32
; CHECK-NEXT:    [[OTHER:%.*]] = trunc i64 [[I]] to i32
; CHECK-NEXT:    icmp ugt i32 [[LOW]], [[OTHER]]
; CHECK-NEXT:    call void @use(i32 [[OTHER]])
; CHECK-NEXT:    icmp ult i64 [[I]], -7
; CHECK-NEXT:    icmp sgt i64 [[I1]], [[J1]]
define void @compare(ptr %0) {
  br label %loop
loop:
  %i = phi i32 [ 0, %1 ], [ %i1, %loop ]
  %j = phi i32 [ 9, %1 ], [ %j1, %loop ]
  %x = sext i32 %i to i64
  %p = getelementptr i8, ptr %0, i64 %x
  store i8 0, ptr %p, align 1
  %y = sext i32 %j to i64
  %q = getelementptr i8, ptr %0, i64 %y
  store i8 1, ptr %q, align 1
  call void @use(i32 %i)
  %b = icmp eq i32 %i, %i
  %i1 = add nsw i32 %i, 1
  %j1 = add nsw i32 %j, -3
  %t = trunc i64 %x to i32
  %a = icmp ugt i32 %j1, %t
  call void @use(i32 %t)
  %c = icmp ult i32 %i, -7
  %d = icmp sgt i32 %i1, %j1
  %e = select i1 %c, i1 %d, i1 false
  br i1 %e, label %exit, label %loop
exit:
  ret void
}

; Two counters in one loop, whose edges are in the other order. The second one
; uses a value that stayed narrow; both use %1, as does the next loop.
; CHECK-LABEL: @two
; CHECK:         [[N:%.*]] = sext i32 %1 to i64
; CHECK:         [[I:%.*]] = phi i64 [ [[I1:%.*]], %[[LOOP:.*]] ], [ 0, %{{.*}} ]
; CHECK-NEXT:    [[J:%.*]] = phi i64 [ [[J1:%.*]], %[[LOOP]] ], [ 1, %{{.*}} ]
; CHECK-NEXT:    [[LOWJ:%.*]] = trunc nsw i64 [[J]] to i32
; CHECK-NEXT:    [[LOWI:%.*]] = trunc nsw i64 [[I]] to i32
; CHECK-NEXT:    [[X:%.*]] = add nsw i64 [[I]], [[N]]
; CHECK-NEXT:    call void @use64(i64 [[X]])
; CHECK-NEXT:    [[S:%.*]] = add nsw i32 [[LOWI]], 7
; CHECK-NEXT:    [[P:%.*]] = add nsw i32 [[LOWJ]], [[S]]
; CHECK-NEXT:    sext i32 [[P]] to i64
; CHECK:         [[N2:%.*]] = sext i32 %1 to i64
; CHECK:         add nsw i64 %{{.*}}, [[N2]]
define void @two(i1 %0, i32 %1) {
  br i1 %0, label %a, label %b
a:
  br label %loop
loop:
  %i = phi i32 [ %i1, %loop ], [ 0, %a ]
  %j = phi i32 [ %j1, %loop ], [ 1, %a ]
  %x = add nsw i32 %i, %1
  %xx = sext i32 %x to i64
  call void @use64(i64 %xx)
  %s = add nsw i32 %i, 7
  %p = add nsw i32 %j, %s
  %px = sext i32 %p to i64
  call void @use64(i64 %px)
  %jx = sext i32 %j to i64
  call void @use64(i64 %jx)
  %i1 = add nsw i32 %i, 1
  %j1 = add nsw i32 %j, 1
  br i1 %0, label %exit, label %loop
b:
  br label %loop2
loop2:
  %k = phi i32 [ 0, %b ], [ %k1, %loop2 ]
  %y = add nsw i32 %k, %1
  %yx = sext i32 %y to i64
  call void @use64(i64 %yx)
  %k1 = add nsw i32 %k, 1
  br i1 %0, label %exit, label %loop2
exit:
  ret void
}

; Not: a step that can wrap around or changes, a value that can, and extensions
; that are not in the loop, not to 64 bits or of another sign.
; CHECK-LABEL: @refused
; CHECK-NOT:     phi i64
; CHECK-NOT:     trunc
; CHECK:       }
define i64 @refused(i32 %0, ptr %1) {
  br label %loop
loop:
  %a = phi i32 [ 0, %2 ], [ %a1, %loop ]
  %b = phi i32 [ 0, %2 ], [ %b1, %loop ]
  %d = phi i32 [ 0, %2 ], [ %d1, %loop ]
  %e = phi i32 [ 0, %2 ], [ %e1, %loop ]
  %f = phi i16 [ 0, %2 ], [ %f1, %loop ]
  %g = phi i32 [ 0, %2 ], [ %g1, %loop ]
  %h = phi i32 [ 0, %2 ], [ %d1, %loop ]
  %hx = sext i32 %h to i64
  call void @use64(i64 %hx)
  %a1 = add i32 %a, 1
  %ax = sext i32 %a to i64
  call void @use64(i64 %ax)
  %v = load i32, ptr %1
  %b1 = add nsw i32 %b, %v
  %bx = sext i32 %b to i64
  call void @use64(i64 %bx)
  %d1 = add nsw i32 %d, 1
  %d2 = add i32 %d, %0
  %d3 = mul nsw i32 %d, %v
  %dx = sext i32 %d2 to i64
  call void @use64(i64 %dx)
  %dy = sext i32 %d3 to i64
  call void @use64(i64 %dy)
  %e1 = add nsw i32 %e, 1
  %f1 = add nsw i16 %f, 1
  %fx = sext i16 %f to i32
  call void @use(i32 %fx)
  %g1 = add nsw i32 %g, 1
  %gx = zext i32 %g to i64
  call void @use64(i64 %gx)
  %c = icmp eq i32 %a, %0
  br i1 %c, label %exit, label %loop
exit:
  %ex = sext i32 %e to i64
  ret i64 %ex
}
; Not: three edges to the header, and two from the block before it.
; CHECK-LABEL: @edges
; CHECK-NOT:     phi i64
; CHECK:       }
define void @edges(i1 %0, i1 %1) {
  br i1 %0, label %loop, label %b
loop:
  %i = phi i32 [ %i1, %loop ], [ 0, %2 ]
  %x = sext i32 %i to i64
  call void @use64(i64 %x)
  %i1 = add nsw i32 %i, 1
  br i1 %1, label %loop, label %exit
b:
  br label %loop3
loop3:
  %k = phi i32 [ 0, %b ], [ %k1, %loop3 ], [ 5, %again ]
  %y = sext i32 %k to i64
  call void @use64(i64 %y)
  %k1 = add nsw i32 %k, 1
  br i1 %0, label %again, label %loop3
again:
  br i1 %1, label %loop3, label %exit
exit:
  ret void
}

; The loop goes on while the next number is less than %0, so the add does not wrap
; unless the first one does. The start is a constant, or tested before the loop.
; CHECK-LABEL: @unsigned(
; CHECK:         phi i64 [ 0,
; CHECK-NOT:     zext i32 %{{.*}} to i64
; CHECK:         add nuw i64 %{{.*}}, 1
; CHECK:       {{^[0-9]+}}:
; CHECK:         [[S:%.*]] = zext i32 %1 to i64
; CHECK:         phi i64 [ [[S]],
; CHECK:         add nuw i64 %{{.*}}, 1
define void @unsigned(i32 %0, i32 %1) {
  br label %loop
loop:
  %i = phi i32 [ 0, %2 ], [ %i1, %loop ]
  %x = zext i32 %i to i64
  call void @use64(i64 %x)
  %i1 = add i32 %i, 1
  %c = icmp ult i32 %i1, %0
  br i1 %c, label %loop, label %next
next:
  %g = icmp ule i32 %0, %1
  br i1 %g, label %exit, label %b
b:
  br label %loop2
loop2:
  %j = phi i32 [ %1, %b ], [ %j1, %loop2 ]
  %y = zext i32 %j to i64
  call void @use64(i64 %y)
  %j1 = add i32 %j, 1
  %d = icmp uge i32 %j1, %0
  br i1 %d, label %exit, label %loop2
exit:
  ret void
}

; Signed numbers need the other extension and comparison.
; CHECK-LABEL: @wrapping_signed(
; CHECK:         phi i64 [ 0,
; CHECK:         add nsw i64 %{{.*}}, 1
; CHECK:         [[T:%.*]] = trunc nuw i64 %{{.*}} to i32
; CHECK-NEXT:    icmp slt i32 [[T]], 100
define void @wrapping_signed(i32 %0) {
  br label %loop
loop:
  %i = phi i32 [ 0, %1 ], [ %i1, %loop ]
  %x = sext i32 %i to i64
  call void @use64(i64 %x)
  %i1 = add i32 %i, 1
  %c = icmp slt i32 %i1, %0
  br i1 %c, label %loop, label %b
b:
  br label %loop2
loop2:
  %j = phi i32 [ 0, %b ], [ %j1, %loop2 ]
  %y = zext i32 %j to i64
  call void @use64(i64 %y)
  %j1 = add nuw i32 %j, 1
  %d = icmp slt i32 %j1, 100
  br i1 %d, label %loop2, label %exit
exit:
  ret void
}

; Not: the first number may be the greatest, the test may be of another number,
; includes the bound, or is of the current number or of low bits.
; CHECK-LABEL: @may_wrap(
; CHECK-NOT:     add n
; CHECK:       {{^}}}
define void @may_wrap(i32 %0, i32 %1) {
  br label %loop
loop:
  %i = phi i32 [ %1, %2 ], [ %i1, %loop ]
  %x = zext i32 %i to i64
  call void @use64(i64 %x)
  %i1 = add i32 %i, 1
  %c = icmp ult i32 %i1, %0
  br i1 %c, label %loop, label %next
next:
  %g = icmp ult i32 %0, %1
  br i1 %g, label %b, label %exit
b:
  br label %loop2
loop2:
  %j = phi i32 [ %1, %b ], [ %j1, %loop2 ]
  %y = zext i32 %j to i64
  call void @use64(i64 %y)
  %j1 = add i32 %j, 1
  %d = icmp ult i32 %j1, %0
  br i1 %d, label %loop2, label %b2
b2:
  br label %loop3
loop3:
  %k = phi i32 [ 0, %b2 ], [ %k1, %loop3 ]
  %z = zext i32 %k to i64
  call void @use64(i64 %z)
  %k1 = add i32 %k, 1
  %e = icmp ule i32 %k1, %0
  br i1 %e, label %loop3, label %b3
b3:
  br label %loop4
loop4:
  %l = phi i32 [ -1, %b3 ], [ %l1, %loop4 ]
  %u = zext i32 %l to i64
  call void @use64(i64 %u)
  %l1 = add i32 %l, 1
  %f = icmp ult i32 %l1, %0
  br i1 %f, label %loop4, label %b4
b4:
  br label %loop5
loop5:
  %m = phi i32 [ 0, %b4 ], [ %m1, %loop5 ]
  %v = zext i32 %m to i64
  call void @use64(i64 %v)
  %m1 = add i32 %m, 1
  %h = icmp ult i32 %m, %0
  br i1 %h, label %loop5, label %b5
b5:
  %low = trunc i32 %0 to i16
  br label %loop6
loop6:
  %o = phi i32 [ 2147483645, %b5 ], [ %o1, %loop6 ]
  %w = sext i32 %o to i64
  call void @use64(i64 %w)
  %o1 = add i32 %o, 1
  %t = trunc i32 %o1 to i16
  %l6 = icmp slt i16 %t, %low
  br i1 %l6, label %loop6, label %exit
exit:
  ret void
}

; CHECK-LABEL: @locations
; CHECK:         phi i64 {{.*}}, !dbg [[L1:![0-9]+]]
; CHECK:         add nsw i64 {{.*}}, !dbg [[L2:![0-9]+]]
; CHECK-DAG:   [[L1]] = !DILocation(line: 2,
; CHECK-DAG:   [[L2]] = !DILocation(line: 3,
define void @locations(i1 %0) !dbg !4 {
  br label %loop
loop:
  %i = phi i32 [ 0, %1 ], [ %j, %loop ], !dbg !5
  %x = sext i32 %i to i64
  call void @use64(i64 %x), !dbg !6
  %j = add nsw i32 %i, 1, !dbg !6
  br i1 %0, label %exit, label %loop
exit:
  ret void
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C, file: !1, emissionKind: LineTablesOnly)
!1 = !DIFile(filename: "a.c", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DISubroutineType(types: !{})
!4 = distinct !DISubprogram(name: "locations", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!5 = !DILocation(line: 2, scope: !4)
!6 = !DILocation(line: 3, scope: !4)
