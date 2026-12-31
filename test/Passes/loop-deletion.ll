; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=loop-deletion -S %t.bc -o - | FileCheck %s

target datalayout = "e-i64:64-n8:16:32:64"

@g = global i32 0
declare void @use(i32)
declare i32 @pure(i32) memory(none) nounwind willreturn
declare i32 @may_not_return(i32) memory(none) nounwind

; Without the loops in it, the outer loop has no effect either. Two ways lead
; into it.
; CHECK-LABEL: @nested(
; CHECK-NOT:     icmp
; CHECK:         %[[V:.*]] = phi i32 [ 7, {{.*}} ], [ 7, {{.*}} ]{{$}}
; CHECK-NEXT:    ret i32 %[[V]]
define i32 @nested(ptr %p, i1 %c, i32 %n) {
  br i1 %c, label %a, label %b
a:
  br label %outer
b:
  br label %outer
outer:
  %i = phi i32 [ 0, %a ], [ 1, %b ], [ %i1, %latch ]
  br label %inner
inner:
  %x = load i32, ptr %p
  %y = call i32 @pure(i32 %x)
  %d = icmp eq i32 %y, 0
  br i1 %d, label %inner, label %latch, !llvm.loop !0
latch:
  %i1 = add i32 %i, 1
  %e = icmp eq i32 %x, 1
  br i1 %e, label %exit, label %outer, !llvm.loop !2
exit:
  %v = phi i32 [ 7, %latch ]
  ret i32 %v
}

; Each of these does something, or is not known to end.
; CHECK-LABEL: @effects(
; CHECK:         br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !llvm.loop
; CHECK:         br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !llvm.loop
; CHECK:         br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !llvm.loop
; CHECK:         br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !llvm.loop
; CHECK:         load i32
; CHECK:         br i1
; CHECK:         ret
define i32 @effects(ptr %p) {
  br label %stores
stores:
  %a = load i32, ptr %p
  store i32 0, ptr %p
  %ac = icmp eq i32 %a, 0
  br i1 %ac, label %stores, label %volatile, !llvm.loop !3
volatile:
  %b = load volatile i32, ptr %p
  %bc = icmp eq i32 %b, 0
  br i1 %bc, label %volatile, label %calls, !llvm.loop !4
calls:
  %c = load i32, ptr %p
  %cv = call i32 @may_not_return(i32 %c)
  %cc = icmp eq i32 %c, 0
  br i1 %cc, label %calls, label %computes, !llvm.loop !5
computes:
  %d = load i32, ptr %p
  %dc = icmp eq i32 %d, 0
  br i1 %dc, label %computes, label %forever, !llvm.loop !6
forever:
  %e = load i32, ptr %p
  %ec = icmp eq i32 %e, 0
  br i1 %ec, label %forever, label %exit
exit:
  ret i32 %d
}

; The way out decides about the value.
; CHECK-LABEL: @two_values(
; CHECK:         phi i32 [ 1, {{.*}} ], [ 2, {{.*}} ]
; CHECK-LABEL: @one_value(
; CHECK-NOT:     icmp
; CHECK:         phi i32 [ 1, {{[^]]*}} ]{{$}}
define i32 @two_values(ptr %p) {
  br label %loop
loop:
  %a = load i32, ptr %p
  %c = icmp eq i32 %a, 0
  br i1 %c, label %latch, label %exit
latch:
  %d = icmp eq i32 %a, 1
  br i1 %d, label %loop, label %exit, !llvm.loop !7
exit:
  %v = phi i32 [ 1, %loop ], [ 2, %latch ]
  ret i32 %v
}
define i32 @one_value(ptr %p) {
  br label %loop
loop:
  %a = load i32, ptr %p
  %c = icmp eq i32 %a, 0
  br i1 %c, label %latch, label %exit
latch:
  %d = icmp eq i32 %a, 1
  br i1 %d, label %loop, label %exit, !llvm.loop !7
exit:
  %v = phi i32 [ 1, %loop ], [ 1, %latch ]
  ret i32 %v
}

; The metadata is meant for the inner loop. The outer one may run forever.
; CHECK-LABEL: @shared_latch(
; CHECK:         br i1 {{.*}}, !llvm.loop
define void @shared_latch(ptr %p) {
  br label %outer
outer:
  %a = load i32, ptr %p
  %c = icmp eq i32 %a, 0
  br i1 %c, label %inner, label %exit
inner:
  %b = load i32, ptr %p
  %d = icmp eq i32 %b, 0
  br i1 %d, label %inner, label %outer, !llvm.loop !8
exit:
  ret void
}

; Without metadata, a counter tells that the loop ends.
; CHECK-LABEL: @array(
; CHECK-NEXT:    %[[E:.*]] = getelementptr
; CHECK-NEXT:    br label
; CHECK-NOT:     icmp
; CHECK:         ret void
define void @array(ptr %p) {
  %end = getelementptr inbounds i8, ptr %p, i64 64
  br label %loop
loop:
  %a = phi ptr [ %p, %0 ], [ %a1, %loop ]
  %a1 = getelementptr inbounds i8, ptr %a, i64 16
  %c = icmp eq ptr %a1, %end
  br i1 %c, label %exit, label %loop
exit:
  ret void
}
; CHECK-LABEL: @less(
; CHECK-NOT:     icmp
; CHECK:         ret void
define void @less(i32 %n) {
  br label %loop
loop:
  %i = phi i32 [ 0, %0 ], [ %i1, %loop ]
  %i1 = add i32 %i, 1
  %c = icmp ult i32 %i, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
; If %n is the greatest number, the loop does not end.
; CHECK-LABEL: @less_or_equal(
; CHECK:         icmp
define void @less_or_equal(i32 %n) {
  br label %loop
loop:
  %i = phi i32 [ 0, %0 ], [ %i1, %loop ]
  %i1 = add i32 %i, 1
  %c = icmp ule i32 %i, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
; The bound changes.
; CHECK-LABEL: @moving_bound(
; CHECK:         icmp
define void @moving_bound(ptr %p) {
  br label %loop
loop:
  %i = phi i32 [ 0, %0 ], [ %i1, %loop ]
  %i1 = add i32 %i, 1
  %n = load i32, ptr %p
  %c = icmp slt i32 %i, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
; The phi has another value for the way past the loop, from the block before it.
; CHECK-LABEL: @way_past(
; CHECK:         phi i32 [ 5, {{.*}} ], [ 0, {{.*}} ]
define i32 @way_past(i32 %n) {
  %g = icmp ugt i32 %n, 1
  br i1 %g, label %loop, label %exit
loop:
  %i = phi i32 [ 1, %0 ], [ %i1, %loop ]
  %i1 = add i32 %i, 1
  %c = icmp ult i32 %i1, %n
  br i1 %c, label %loop, label %exit
exit:
  %r = phi i32 [ 5, %loop ], [ 0, %0 ]
  ret i32 %r
}

!0 = distinct !{!0, !1}
!1 = !{!"llvm.loop.mustprogress"}
!2 = distinct !{!2, !1}
!3 = distinct !{!3, !1}
!4 = distinct !{!4, !1}
!5 = distinct !{!5, !1}
!6 = distinct !{!6, !1}
!7 = distinct !{!7, !1}
!8 = distinct !{!8, !1}
