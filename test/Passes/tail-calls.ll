; RUN: miniopt -verify -passes=tail-calls -S %s -o - | FileCheck %s
; RUN: miniopt -passes=tail-calls %s -o %t.out.bc && llvm-dis %t.out.bc -o - | FileCheck %s

declare void @f()
declare void @g(ptr)
declare void @borrow(ptr captures(none))
declare ptr @same(ptr) memory(read)
declare i32 @setjmp(ptr) returns_twice
declare i32 @__gxx_personality_v0(...)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare ptr @llvm.frameaddress.p0(i32)
declare double @llvm.fabs.f64(double)

; Calls before the escape are marked, unless they get the slot.
; CHECK-LABEL: @escape(
; CHECK:         tail call void @f()
; CHECK:         {{^ *}}call void @borrow(
; CHECK:         tail call void @f()
; CHECK:         {{^ *}}call void @g(
; CHECK:         {{^ *}}call void @f()
; CHECK:         {{^ *}}call void @f()
; CHECK:         tail call void @f()
define void @escape(i1 %0) {
  %s = alloca [2 x i32]
  %p = getelementptr i8, ptr %s, i64 4
  call void @f()
  call void @borrow(ptr %p)
  br i1 %0, label %a, label %b
a:
  call void @f()
  call void @g(ptr %p)
  call void @f()
  br label %join
join:
  call void @f()
  ret void
b:
  call void @f()
  ret void
}

; The second iteration comes after the escape.
; CHECK-LABEL: @loop(
; CHECK:         {{^ *}}call void @f()
define void @loop(ptr %0, i1 %1) {
  %s = alloca i32
  br label %loop
loop:
  call void @f()
  store ptr %s, ptr %0
  br i1 %1, label %loop, label %exit
exit:
  ret void
}

; Phis, selects and results of calls are addresses too; loads and comparisons are not.
; CHECK-LABEL: @derived(
; CHECK:         = call ptr @same(
; CHECK:         {{^ *}}call void @borrow(
; CHECK:         tail call void @g(ptr %{{.*}})
; CHECK-NEXT:    ret void
define void @derived(ptr %0, i1 %1) {
  %s = alloca ptr
  store ptr %0, ptr %s
  br label %next
next:
  %a = phi ptr [ %s, %2 ]
  %b = select i1 %1, ptr %a, ptr %0
  %c = call ptr @same(ptr %b)
  call void @borrow(ptr %c)
  %d = icmp eq ptr %c, %0
  %e = load ptr, ptr %s
  call void @g(ptr %e)
  ret void
}

; CHECK-LABEL: @byval(
; CHECK:         {{^ *}}call void @borrow(ptr %0)
define void @byval(ptr byval(i32) %0) {
  call void @borrow(ptr %0)
  ret void
}

; CHECK-LABEL: @frame(
; CHECK:         {{^ *}}call void @borrow(
define void @frame() {
  %p = call ptr @llvm.frameaddress.p0(i32 0)
  call void @borrow(ptr %p)
  ret void
}

; CHECK-LABEL: @returns_twice(
; CHECK:         {{^ *}}call void @f()
define void @returns_twice(ptr %0) {
  %r = call i32 @setjmp(ptr %0)
  call void @f()
  ret void
}

; CHECK-LABEL: @returns_twice_invoke(
; CHECK:         {{^ *}}call void @f()
define void @returns_twice_invoke(ptr %0) personality ptr @__gxx_personality_v0 {
  %r = invoke i32 @setjmp(ptr %0) to label %next unwind label %unwind
next:
  call void @f()
  ret void
unwind:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
}

; Of the intrinsics, only those of memory become calls.
; CHECK-LABEL: @kinds(
; CHECK:         {{^ *}}notail call void @f()
; CHECK:         = call double @llvm.fabs
; CHECK:         tail call void @llvm.memcpy
define double @kinds(ptr %0, ptr %1, i64 %2, double %3) {
  notail call void @f()
  %a = call double @llvm.fabs.f64(double %3)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %1, i64 %2, i1 false)
  ret double %a
}
