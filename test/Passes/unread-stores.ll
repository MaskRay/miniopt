; Stores to an internal variable go if no function that stays reads it.
; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=inline -S %t.bc -o - | FileCheck %s
; RUN: miniopt -verify -threads=2 -passes=inline -S %t.bc -o - | FileCheck %s

@unread = internal global [4 x i32] zeroinitializer
@read_by_dead = internal global i32 0
@read = internal global i32 0
@read_by_index = internal global [4 x i32] zeroinitializer
@volatile = internal global i32 0
@external = global i32 0

; CHECK-LABEL: @f
; CHECK-NEXT:    store i32 %0, ptr @read,
; CHECK-NEXT:    store i32 %0, ptr @read_by_index,
; CHECK-NEXT:    store volatile i32 %0, ptr @volatile,
; CHECK-NEXT:    store i32 %0, ptr @external,
; CHECK-NEXT:    ret void
define void @f(i32 %0, i64 %1, ptr %2) {
  store i32 %0, ptr @unread
  %x = mul i64 %1, 3
  %p = getelementptr i32, ptr @unread, i64 %x
  store i32 %0, ptr %p
  call void @llvm.memset.p0.i64(ptr @unread, i8 0, i64 16, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr @unread, ptr %2, i64 16, i1 false)
  store i32 %0, ptr @read_by_dead
  store i32 %0, ptr @read
  store i32 %0, ptr @read_by_index
  store volatile i32 %0, ptr @volatile
  store i32 %0, ptr @external
  ret void
}

define internal i32 @dead() {
  %v = load i32, ptr @read_by_dead
  ret i32 %v
}

define i32 @reads(i64 %0) {
  %v = load i32, ptr @read
  %p = getelementptr i32, ptr @read_by_index, i64 %0
  %w = load i32, ptr %p
  %r = add i32 %v, %w
  ret i32 %r
}

