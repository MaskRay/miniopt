; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=inline,gvn,licm -S %t.bc -o - | FileCheck %s

target datalayout = "e-i64:64-n8:16:32:64"

@g = global i32 0
declare void @use(i32)
declare void @may_read() memory(read) nounwind
declare void @may_throw() memory(read) willreturn
declare ptr @malloc(i64) memory(inaccessiblemem: readwrite) nounwind willreturn

; What a function does to its own slots does not count, so this only reads what
; %0 points to.
define i32 @reads(ptr %0) noinline {
  %s = alloca i32
  %v = load i32, ptr %0
  store i32 %v, ptr %s
  call void @slot(ptr %s)
  %w = load i32, ptr %s
  ret i32 %w
}
define void @slot(ptr %0) noinline {
  store i32 1, ptr %0
  ret void
}
; CHECK-LABEL: @call_reads(
; CHECK-NEXT:    [[A:%.*]] = call i32 @reads(ptr %0)
; CHECK-NEXT:    mul i32 [[A]], [[A]]
; CHECK-NEXT:    ret
define i32 @call_reads(ptr %0) {
  %a = call i32 @reads(ptr %0)
  %b = call i32 @reads(ptr %0)
  %c = call i32 @reads(ptr @g)
  %d = mul i32 %a, %b
  ret i32 %d
}

; It writes only through its argument, and does not keep that.
define void @writes(ptr %0) noinline {
  store i32 1, ptr %0
  ret void
}
; CHECK-LABEL: @call_writes(
; CHECK:         call void @writes(ptr noalias %0)
; CHECK-NEXT:    ret i32 7
define i32 @call_writes(ptr noalias %0) {
  %s = alloca i32
  store i32 7, ptr %s
  call void @writes(ptr noalias %0)
  %v = load i32, ptr %s
  ret i32 %v
}
; CHECK-LABEL: @call_writes_same(
; CHECK:         call void @writes(
; CHECK-NEXT:    load i32, ptr %0
define i32 @call_writes_same(ptr %0) {
  store i32 7, ptr %0
  call void @writes(ptr %0)
  %v = load i32, ptr %0
  ret i32 %v
}

; A loop may run forever, so the call stays, but the second one is not needed.
define i32 @loops(ptr %0) noinline {
  br label %loop
loop:
  %v = load i32, ptr %0
  %c = icmp eq i32 %v, 0
  br i1 %c, label %loop, label %exit
exit:
  ret i32 %v
}
; CHECK-LABEL: @call_loops(
; CHECK-NEXT:    call i32 @loops(ptr %0)
; CHECK-NEXT:    ret
define void @call_loops(ptr %0) {
  %a = call i32 @loops(ptr %0)
  %b = call i32 @loops(ptr %0)
  ret void
}

; A recursion that reads leaves a loop if it always runs there.
define i32 @tree(ptr %0) {
  %c = icmp eq ptr %0, null
  br i1 %c, label %exit, label %node
node:
  %l = load ptr, ptr %0
  %a = call i32 @tree(ptr %l)
  %p = getelementptr i8, ptr %0, i64 8
  %r = load ptr, ptr %p
  %b = call i32 @tree(ptr %r)
  %d = add i32 %a, %b
  br label %exit
exit:
  %v = phi i32 [ 1, %1 ], [ %d, %node ]
  ret i32 %v
}
; CHECK-LABEL: @call_tree(
; CHECK-NEXT:    call i32 @tree(ptr %0)
; CHECK-NEXT:    br label
; CHECK-NOT:     call i32
; CHECK:         ret void
; CHECK-NEXT:  }
define void @call_tree(ptr %0, i32 %1) {
  br label %loop
loop:
  %i = phi i32 [ 0, %2 ], [ %j, %loop ]
  %v = call i32 @tree(ptr %0)
  call void @use(i32 %v) memory(none)
  %j = add i32 %i, 1
  %c = icmp eq i32 %j, %1
  br i1 %c, label %exit, label %loop
exit:
  ret void
}

; Through its own calls it writes to more than its argument.
define void @clear(ptr %0) {
  %c = icmp eq ptr %0, null
  br i1 %c, label %exit, label %node
node:
  %l = load ptr, ptr %0
  store ptr null, ptr %0
  call void @clear(ptr %l)
  br label %exit
exit:
  ret void
}
; CHECK-LABEL: @call_clear(
; CHECK:         call void @clear(
; CHECK-NEXT:    load i32, ptr %1
define i32 @call_clear(ptr noalias %0, ptr noalias %1) {
  store i32 7, ptr %1
  call void @clear(ptr %0)
  %v = load i32, ptr %1
  ret i32 %v
}

; Each of these has an effect, or can be replaced by a function with one.
define void @volatile(ptr %0) noinline {
  load volatile i32, ptr %0
  ret void
}
define void @volatile_copy(ptr %0) noinline {
  %s = alloca i32
  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %0, i64 4, i1 true)
  ret void
}
define ptr @allocates() noinline {
  %p = call ptr @malloc(i64 4)
  ret ptr %p
}
define void @throws() noinline {
  call void @may_throw()
  ret void
}
define void @runs_forever() noinline {
  call void @may_read()
  ret void
}
define linkonce_odr void @replaceable() noinline {
  ret void
}
define weak void @replaced() noinline {
  ret void
}
define void @not_optimized() noinline optnone {
  ret void
}
; CHECK-LABEL: @call_all(
; CHECK-NEXT:    call void @use(i32 2)
; CHECK-NEXT:    call void @volatile(ptr %0)
; CHECK-NEXT:    call void @volatile(ptr %0)
; CHECK-NEXT:    call void @volatile_copy(ptr %0)
; CHECK-NEXT:    call i32 @tree(ptr %0)
; CHECK-NEXT:    call ptr @allocates()
; CHECK-NEXT:    call void @throws()
; CHECK-NEXT:    call void @runs_forever()
; CHECK-NEXT:    call void @replaceable()
; CHECK-NEXT:    call void @replaced()
; CHECK-NEXT:    call void @not_optimized()
; CHECK-NEXT:    ret void
define void @call_all(ptr %0) {
  %a = add i32 1, 1
  call void @use(i32 %a)
  call void @volatile(ptr %0)
  call void @volatile(ptr %0)
  call void @volatile_copy(ptr %0)
  call i32 @tree(ptr %0)
  call ptr @allocates()
  call void @throws()
  call void @runs_forever()
  call void @replaceable()
  call void @replaced()
  call void @not_optimized()
  ret void
}

; What these do to memory that is not their argument counts.
define i32 @copies_global() noinline {
  %s = alloca i32
  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr @g, i64 4, i1 false)
  %v = load i32, ptr %s
  ret i32 %v
}
define void @writes_global(ptr %0) noinline {
  store i32 1, ptr @g
  ret void
}
define void @calls_other() noinline {
  call void @use(i32 1)
  ret void
}
; CHECK-LABEL: @call_global(
; CHECK:         call i32 @copies_global()
; CHECK-NEXT:    call void @writes_global(
; CHECK-NEXT:    load i32, ptr @g
; CHECK-NEXT:    call i32 @copies_global()
; CHECK-NEXT:    add
; CHECK-NEXT:    call void @calls_other()
; CHECK-NEXT:    load i32, ptr @g
define i32 @call_global(ptr noalias %0) {
  store i32 2, ptr @g
  %x = call i32 @copies_global()
  call void @writes_global(ptr %0)
  %y = load i32, ptr @g
  %z = call i32 @copies_global()
  %a = add i32 %x, %y
  call void @calls_other()
  %w = load i32, ptr @g
  %b = add i32 %a, %z
  %c = add i32 %b, %w
  ret i32 %c
}

; @cycle_b is finished before @cycle_a, which it calls. So what is known of
; @cycle_a does not change, even that it does not keep its argument.
define void @cycle_a(ptr %0) noinline {
  store i32 1, ptr %0
  call void @cycle_b()
  ret void
}
define void @cycle_b() noinline {
  call void @cycle_a(ptr @g)
  ret void
}
; CHECK-LABEL: @call_cycle(
; CHECK:         call void @use(
; CHECK-NEXT:    load
define i32 @call_cycle() {
  %s = alloca i32
  call void @cycle_a(ptr %s)
  store i32 7, ptr %s
  call void @use(i32 1)
  %v = load i32, ptr %s
  ret i32 %v
}

; It returns its argument, so others may have it.
define ptr @returns(ptr %0) noinline {
  ret ptr %0
}
; CHECK-LABEL: @call_returns(
; CHECK:         call void @use(i32 1)
; CHECK-NEXT:    load i32
define i32 @call_returns(ptr %0) {
  %s = alloca i32
  store i32 7, ptr %s
  %p = call ptr @returns(ptr %s)
  store ptr %p, ptr %0
  call void @use(i32 1)
  %v = load i32, ptr %s
  ret i32 %v
}
