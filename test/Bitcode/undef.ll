; undef => freeze poison, in the entry block for all uses. Elements of constants stay.
; RUN: llvm-as %s -o %t.bc
; RUN: miniopt -verify -S %t.bc -o - | FileCheck %s

; CHECK: @g = global [2 x i32] [i32 undef, i32 1]
@g = global [2 x i32] [i32 undef, i32 1]

; CHECK-LABEL: @operands
; CHECK-NEXT:  [[U:%.*]] = freeze i32 poison
; CHECK-NEXT:  [[S:%.*]] = freeze { i32, i32 } poison
; CHECK-NEXT:  br i1 %0
; CHECK:       insertvalue { i32, i32 } [[S]], i32 %1, 0
; CHECK:       [[V:%.*]] = phi i32 [ %1, %{{.*}} ], [ [[U]], %2 ]
; CHECK-NEXT:  add i32 [[V]], [[U]]
define i32 @operands(i1 %0, i32 %1) {
  br i1 %0, label %a, label %b
a:
  %s = insertvalue { i32, i32 } undef, i32 %1, 0
  call void @use({ i32, i32 } %s)
  br label %b
b:
  %v = phi i32 [ %1, %a ], [ undef, %2 ]
  %w = add i32 %v, undef
  ret i32 %w
}
declare void @use({ i32, i32 })

; CHECK-LABEL: @first
; CHECK-NEXT:  [[U:%.*]] = freeze i32 poison
; CHECK-NEXT:  ret i32 [[U]]
define i32 @first() {
  ret i32 undef
}

; CHECK-LABEL: @elements
; CHECK-NEXT:  add <2 x i32> %0, <i32 undef, i32 1>
define <2 x i32> @elements(<2 x i32> %0) {
  %a = add <2 x i32> %0, <i32 undef, i32 1>
  ret <2 x i32> %a
}
