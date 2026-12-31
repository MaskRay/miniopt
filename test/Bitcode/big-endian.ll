; Splitting a value in memory assumes that its low part comes first.
; RUN: miniopt -verify -passes=sroa %s -o /dev/null 2>&1 | FileCheck %s

; CHECK: not optimized: data layout
target datalayout = "E"

define i32 @f(i64 %0) {
  %a = alloca i64
  store i64 %0, ptr %a
  %v = load i32, ptr %a
  ret i32 %v
}
