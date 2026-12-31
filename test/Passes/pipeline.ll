; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=default -S %t.bc -o - | FileCheck %s

; The ways are empty only after gvn: then the maximum is a select.
; CHECK-LABEL: @max(
; CHECK:         [[C:%.*]] = icmp sgt i32 [[A:%.*]], [[B:%.*]]
; CHECK-NEXT:    [[M:%.*]] = select i1 [[C]], i32 [[A]], i32 [[B]]
; CHECK-NEXT:    ret i32 [[M]]
define i32 @max(ptr %0, ptr %1) {
  %a = load i32, ptr %0, align 4
  %b = load i32, ptr %1, align 4
  %c = icmp sgt i32 %a, %b
  br i1 %c, label %first, label %second
first:
  %x = load i32, ptr %0, align 4
  br label %exit
second:
  %y = load i32, ptr %1, align 4
  br label %exit
exit:
  %m = phi i32 [ %x, %first ], [ %y, %second ]
  ret i32 %m
}

; The block of the addition is gone only after gvn: then the loop is vectorized.
; CHECK-LABEL: @sum_of_positive(
; CHECK:         select <4 x i1>
define i32 @sum_of_positive(ptr %p, i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %latch ]
  %s = phi i32 [ 0, %entry ], [ %s.next, %latch ]
  %q = getelementptr inbounds i32, ptr %p, i64 %i
  %x = load i32, ptr %q, align 4
  %c = icmp sgt i32 %x, 0
  br i1 %c, label %add, label %latch
add:
  %y = load i32, ptr %q, align 4
  %t = add i32 %s, %y
  br label %latch
latch:
  %s.next = phi i32 [ %t, %add ], [ %s, %loop ]
  %i.next = add nuw nsw i64 %i, 1
  %e = icmp slt i64 %i.next, %n
  br i1 %e, label %loop, label %exit
exit:
  ret i32 %s.next
}
