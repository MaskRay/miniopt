; An internal variable goes with the stores to it if no function that stays reads it.
; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=inline -S %t.bc -o - | FileCheck %s
; RUN: miniopt -verify -threads=2 -passes=inline -S %t.bc -o - | FileCheck %s

; CHECK-NOT:   @{{unread|read_by_dead}}
; CHECK:       @read =
; CHECK-NEXT:  @read_by_index =
; CHECK-NEXT:  @volatile =
; CHECK-NEXT:  @external =
; CHECK-NEXT:  @used =
; CHECK-NEXT:  @in_initializer =
; CHECK-NEXT:  @pointer =
; CHECK-NEXT:  @aliased =
; CHECK-NEXT:  @llvm.compiler.used =
; CHECK-EMPTY:
; CHECK-NEXT:  @alias =
@unread = internal global [4 x i32] zeroinitializer, !dbg !0
@read_by_dead = internal global i32 0
@read = internal global i32 0
@read_by_index = internal global [4 x i32] zeroinitializer
@volatile = internal global i32 0
@external = global i32 0
@used = internal global i32 0
@in_initializer = internal global i32 0
@pointer = global ptr @in_initializer
@aliased = internal global i32 0
@llvm.compiler.used = appending global [1 x ptr] [ptr @used], section "llvm.metadata"
@alias = alias i32, ptr @aliased

; CHECK-LABEL: @f
; CHECK-NEXT:    store i32 %0, ptr @read,
; CHECK-NEXT:    store i32 %0, ptr @read_by_index,
; CHECK-NEXT:    store volatile i32 %0, ptr @volatile,
; CHECK-NEXT:    store i32 %0, ptr @external,
; CHECK-NEXT:    store i32 %0, ptr @used,
; CHECK-NEXT:    store i32 %0, ptr @in_initializer,
; CHECK-NEXT:    store i32 %0, ptr @aliased,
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
  store i32 %0, ptr @used
  store i32 %0, ptr @in_initializer
  store i32 %0, ptr @aliased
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

; The debugger still knows the variable, without a place.
; CHECK: distinct !DIGlobalVariable(name: "unread"
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!6}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "unread", scope: !2, file: !3, line: 1, type: !5, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !4)
!3 = !DIFile(filename: "a.c", directory: "/")
!4 = !{!0}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = !{i32 2, !"Debug Info Version", i32 3}
