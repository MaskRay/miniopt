; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=inline %t.bc -o %t.out.bc
; RUN: opt -passes=verify -S %t.out.bc | FileCheck %s

@g = global [24 x i8] zeroinitializer

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @use(ptr)
declare void @use_int(i32)
declare void @use_bool(i1)

; Lets the module have the declaration in use.
define void @copy(ptr %0, ptr %1) {
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %1, i64 8, i1 false)
  ret void
}

; The callee gets a copy, whose slot is in the first block. Its address is not that of the argument.
; CHECK-LABEL: define void @in_loop(
; CHECK-NEXT:    [[SLOT:%.*]] = alloca [24 x i8], align 16
; CHECK-NEXT:    br label %[[L:.*]]
; CHECK:       [[L]]:
; CHECK-NEXT:    call void @llvm.memcpy.p0.p0.i64(ptr align 16 [[SLOT]], ptr align 1 @g, i64 24, i1 false)
; CHECK-NEXT:    store i32 6, ptr [[SLOT]], align 4
; CHECK-NEXT:    [[C:%.*]] = icmp eq ptr [[SLOT]], @g
; CHECK-NEXT:    call void @use_bool(i1 [[C]])
; CHECK-NEXT:    call void @use(ptr [[SLOT]])
; CHECK-NEXT:    br label %[[L]]
define void @in_loop() {
  br label %l
l:
  call void @writes(ptr byval([24 x i8]) align 16 @g, i32 5)
  br label %l
}
define void @writes(ptr byval([24 x i8]) align 16 %p, i32 %n) {
  %m = add i32 %n, 1
  store i32 %m, ptr %p
  %c = icmp eq ptr %p, @g
  call void @use_bool(i1 %c)
  call void @use(ptr %p)
  ret void
}

; The copy of 8 words that the call would make is a part of its cost.
; CHECK-LABEL: define void @cost(
; CHECK-NEXT:    alloca [64 x i8]
; CHECK-NOT:     @large
; CHECK:         call void @large(ptr %0)
; CHECK-NEXT:    ret void
define void @cost(ptr %0) {
  call void @large_byval(ptr byval([64 x i8]) %0)
  call void @large(ptr %0)
  ret void
}
define void @large_byval(ptr byval([64 x i8]) %p) {
  call void @use_int(i32 1)
  call void @use_int(i32 2)
  call void @use_int(i32 3)
  call void @use_int(i32 4)
  call void @use_int(i32 5)
  call void @use_int(i32 6)
  call void @use_int(i32 7)
  call void @use_int(i32 8)
  call void @use_int(i32 9)
  call void @use_int(i32 10)
  call void @use_int(i32 11)
  call void @use(ptr %p)
  ret void
}
define void @large(ptr %p) {
  call void @use_int(i32 1)
  call void @use_int(i32 2)
  call void @use_int(i32 3)
  call void @use_int(i32 4)
  call void @use_int(i32 5)
  call void @use_int(i32 6)
  call void @use_int(i32 7)
  call void @use_int(i32 8)
  call void @use_int(i32 9)
  call void @use_int(i32 10)
  call void @use_int(i32 11)
  call void @use(ptr %p)
  ret void
}

; The slot counts for the limit of recursive callers.
; CHECK-LABEL: define void @recursive(
; CHECK-NEXT:    call void @large_slot(
; CHECK-NEXT:    call void @recursive(
define void @recursive(ptr %0) {
  call void @large_slot(ptr byval([1025 x i8]) %0)
  call void @recursive(ptr %0)
  ret void
}
define void @large_slot(ptr byval([1025 x i8]) %p) {
  call void @use(ptr %p)
  ret void
}

; An argument without bytes has no copy.
; CHECK-LABEL: define void @calls_empty(
; CHECK-NEXT:    call void @empty(
define void @calls_empty(ptr %0) {
  call void @empty(ptr byval({}) %0)
  ret void
}
define void @empty(ptr byval({}) %p) {
  call void @use(ptr %p)
  ret void
}
