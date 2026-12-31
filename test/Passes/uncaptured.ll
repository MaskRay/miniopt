; No function gives the address of @table away, but the rotation makes a phi of
; it: the store to %g may write what %v loads.
; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=loop-rotate,gvn -S %t.bc -o - | FileCheck %s

@table = internal global [8 x i32] zeroinitializer

; CHECK-LABEL: @f
; CHECK:         [[G:%.*]] = phi ptr
; CHECK:         store i32 1, ptr @table
; CHECK-NEXT:    store i32 2, ptr [[G]]
; CHECK-NEXT:    load i32, ptr @table
define i32 @f(i64 %0) {
  br label %loop
loop:
  %i = phi i64 [ 0, %1 ], [ %n, %body ]
  %s = phi i32 [ 0, %1 ], [ %v, %body ]
  %g = getelementptr i32, ptr @table, i64 %i
  %c = icmp ult i64 %i, %0
  br i1 %c, label %body, label %exit
body:
  store i32 1, ptr @table
  store i32 2, ptr %g
  %v = load i32, ptr @table
  %n = add i64 %i, 1
  br label %loop
exit:
  ret i32 %s
}
