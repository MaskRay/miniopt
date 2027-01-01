; RUN: miniopt -verify -passes=comparisons-to-switch -S %s -o - | FileCheck %s

declare void @a()
declare void @b()

; The constants may have any order, and a comparison may be ne. The second comparison with 12 has no effect.
; CHECK-LABEL: @chain(
; CHECK-NEXT:    switch i8 %0, label %[[NONE:.*]] [
; CHECK-NEXT:      i8 10, label %[[A:.*]]
; CHECK-NEXT:      i8 12, label %[[B:.*]]
; CHECK-NEXT:      i8 11, label %[[A]]
; CHECK-NEXT:    ]
; CHECK:       [[A]]:
; CHECK-NEXT:    call void @a()
; CHECK:       [[B]]:
; CHECK-NEXT:    call void @b()
; CHECK:       [[NONE]]:
; CHECK-NEXT:    ret void
define void @chain(i8 %0) {
  %c = icmp eq i8 %0, 10
  br i1 %c, label %a, label %2
2:
  %d = icmp ne i8 %0, 12
  br i1 %d, label %3, label %b
3:
  %e = icmp eq i8 %0, 12
  br i1 %e, label %a, label %4
4:
  %f = icmp eq i8 %0, 11
  br i1 %f, label %a, label %none
a:
  call void @a()
  ret void
b:
  call void @b()
  ret void
none:
  ret void
}

; A switch behind a comparison. The last block leads back to the first.
; CHECK-LABEL: @loop(
; CHECK:       [[L:.*]]:
; CHECK:         switch i32 %0, label %[[L]] [
; CHECK-NEXT:      i32 1, label %[[X:.*]]
; CHECK-NEXT:      i32 2, label %[[X]]
; CHECK-NEXT:      i32 3, label %[[X]]
; CHECK-NEXT:    ]
define void @loop(i32 %0) {
entry:
  br label %loop
loop:
  %c = icmp eq i32 %0, 1
  br i1 %c, label %exit, label %next
next:
  switch i32 %0, label %loop [ i32 2, label %exit
                               i32 3, label %exit ]
exit:
  ret void
}

; The phi has one value on all edges from the chain, also on the edge that is taken for no constant.
; CHECK-LABEL: @same_value(
; CHECK:         switch i32 %0, label %[[E:.*]] [
; CHECK-COUNT-3:   label %[[E]]
; CHECK:         phi i32 [ 7, %[[S:.*]] ], [ 7, %[[S]] ], [ 7, %[[S]] ], [ 7, %[[S]] ]
define i32 @same_value(i32 %0) {
  %c = icmp eq i32 %0, 1
  br i1 %c, label %exit, label %2
2:
  %d = icmp eq i32 %0, 2
  br i1 %d, label %exit, label %3
3:
  %e = icmp eq i32 %0, 3
  br i1 %e, label %exit, label %exit
exit:
  %r = phi i32 [ 7, %1 ], [ 7, %2 ], [ 7, %3 ], [ 7, %3 ]
  ret i32 %r
}

; The phi has other values for 4, and then also if no constant matches.
; CHECK-LABEL: @other_value(
; CHECK:         switch i32 %0, label %[[R:.*]] [
; CHECK-NEXT:      i32 1, label %[[E:.*]]
; CHECK-NEXT:      i32 2, label %[[E]]
; CHECK-NEXT:      i32 3, label %[[E]]
; CHECK-NEXT:    ]
; CHECK:       [[R]]:
; CHECK-NEXT:    icmp eq i32 %0, 4
define i32 @other_value(i32 %0, i32 %1) {
  %c = icmp eq i32 %0, 1
  br i1 %c, label %exit, label %3
3:
  %d = icmp eq i32 %0, 2
  br i1 %d, label %exit, label %4
4:
  %e = icmp eq i32 %0, 3
  br i1 %e, label %exit, label %5
5:
  %f = icmp eq i32 %0, 4
  br i1 %f, label %exit, label %none
exit:
  %r = phi i32 [ %1, %2 ], [ %1, %3 ], [ %1, %4 ], [ 0, %5 ]
  ret i32 %r
none:
  ret i32 9
}

; CHECK-LABEL: @other_default(
; CHECK-NOT:     switch
; CHECK:         ret i32
define i32 @other_default(i32 %0) {
  %c = icmp eq i32 %0, 1
  br i1 %c, label %exit, label %2
2:
  %d = icmp eq i32 %0, 2
  br i1 %d, label %exit, label %3
3:
  %e = icmp eq i32 %0, 3
  br i1 %e, label %b, label %exit
b:
  ret i32 9
exit:
  %r = phi i32 [ 7, %1 ], [ 7, %2 ], [ 8, %3 ]
  ret i32 %r
}

; Two constants; another value, an order, no constant, other ops, another use of the comparison, a second predecessor, a
; known probability.
; CHECK-LABEL: @keep(
; CHECK-NOT:     switch
; CHECK:       }
define void @keep(i32 %0, i32 %1, ptr %p) {
  %c0 = icmp eq i32 %0, 1
  br i1 %c0, label %exit, label %b0
b0:
  %c1 = icmp eq i32 %0, 2
  br i1 %c1, label %exit, label %b1
b1:
  %c2 = icmp eq i32 %1, 3
  br i1 %c2, label %exit, label %b2
b2:
  %c3 = icmp eq i32 %1, 2
  store volatile i32 0, ptr %p
  br i1 %c3, label %exit, label %b3
b3:
  %c4 = icmp ugt i32 %1, 3
  br i1 %c4, label %exit, label %b4
b4:
  %c5 = icmp eq i32 %1, 4
  br i1 %c5, label %exit, label %b5
b5:
  %c6 = icmp eq i32 %1, 5
  br i1 %c6, label %exit, label %b6
b6:
  store volatile i32 0, ptr %p
  %c7 = icmp eq i32 %1, 6
  br i1 %c7, label %exit, label %b7
b7:
  %c8 = icmp eq i32 %1, 7
  br i1 %c8, label %exit, label %b8
b8:
  %c9 = icmp eq i32 %1, %0
  br i1 %c9, label %exit, label %b9
b9:
  %c10 = icmp eq i32 %1, 8
  br i1 %c10, label %exit, label %b10
b10:
  %c11 = icmp eq i32 %1, 9
  br i1 %c11, label %b12, label %b11
b11:
  %c12 = icmp eq i32 %1, 10
  br i1 %c12, label %use, label %b12
b12:
  %c13 = icmp eq i32 %1, 11
  br i1 %c13, label %exit, label %b13
b13:
  %c14 = icmp eq i32 %1, 12
  br i1 %c14, label %exit, label %b14
b14:
  %c15 = icmp eq i32 %1, 13
  br i1 %c15, label %exit, label %exit, !prof !0
use:
  store volatile i1 %c12, ptr %p
  br label %exit
exit:
  ret void
}

; CHECK-LABEL: @op_before_branch(
; CHECK-NOT:     switch
; CHECK:       }
define void @op_before_branch(i32 %0) {
  %c = icmp eq i32 %0, 1
  br i1 %c, label %exit, label %2
2:
  %d = icmp eq i32 %0, 2
  call void @a()
  br i1 %d, label %exit, label %3
3:
  %e = icmp eq i32 %0, 3
  br i1 %e, label %exit, label %none
none:
  call void @b()
  ret void
exit:
  ret void
}

; The metadata of a branch or a switch stays.
; CHECK-LABEL: @metadata(
; CHECK:         icmp
; CHECK-NEXT:    br i1 {{.*}}, !unpredictable
; CHECK:         icmp
; CHECK-NEXT:    br i1
; CHECK:         icmp
; CHECK-NEXT:    br i1
; CHECK:         switch
; CHECK-NEXT:      i32 3,
; CHECK-NEXT:      i32 4,
; CHECK-NEXT:    ], !prof
define void @metadata(i32 %0) {
  %c = icmp eq i32 %0, 1
  br i1 %c, label %exit, label %2, !unpredictable !1
2:
  %d = icmp eq i32 %0, 2
  br i1 %d, label %exit, label %3
3:
  %e = icmp eq i32 %0, 5
  br i1 %e, label %exit, label %4
4:
  switch i32 %0, label %none [ i32 3, label %exit
                               i32 4, label %exit ], !prof !2
none:
  call void @a()
  ret void
exit:
  ret void
}

!0 = !{!"branch_weights", i32 1, i32 99}
!1 = !{}
!2 = !{!"branch_weights", i32 1, i32 99, i32 5}
