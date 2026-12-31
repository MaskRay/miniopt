; What passes add to a module, and what they leave of it.
; RUN: llvm-as %s -o %t.1 && opt -discard-value-names %t.1 -o %t.bc
; RUN: miniopt -verify -passes=inline,sroa,instcombine %t.bc -o %t.1.bc 2>&1 | FileCheck %s --check-prefix=REPORT --allow-empty
; RUN: miniopt -threads=3 -passes=inline,sroa,instcombine %t.bc -o %t.2.bc && cmp %t.1.bc %t.2.bc
; RUN: opt -passes=verify -S %t.1.bc | FileCheck %s --implicit-check-not='define internal'
; RUN: not grep unused_name %t.1.bc

; REPORT-NOT: {{.}}

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%pair = type { [16 x i8], [40 x i8] }

; The comdats between go away with their functions.
; CHECK-DAG: $kept = comdat any
; CHECK-DAG: $kept2 = comdat largest
; CHECK-DAG: @variable = weak_odr global i32 1, comdat($kept2)
; CHECK-DAG: @alias = alias void (ptr), ptr @kept2
$kept = comdat any
$unused_name = comdat any
$unused_name2 = comdat any
$kept2 = comdat largest
@variable = weak_odr global i32 1, comdat($kept2)
@alias = alias void (ptr), ptr @kept2
define weak_odr void @kept() comdat {
  ret void
}
define linkonce_odr void @unused_name(ptr %p) comdat {
  ret void
}
define linkonce_odr void @unused_name2(ptr %p) comdat {
  ret void
}
; CHECK: define weak_odr void @kept2(ptr %0) comdat {
define weak_odr void @kept2(ptr %p) comdat {
  call void @unused_name(ptr %p)
  call void @unused_name2(ptr %p)
  ret void
}

declare i32 @__gxx_personality_v0(...)
declare void @use(ptr)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)

; The caller gets the personality and attributes of the callee, which goes away.
; CHECK:       define void @caller() #[[ATTRS:[0-9]+]] personality ptr @__gxx_personality_v0 {
; CHECK:         invoke void @use(ptr null)
define void @caller() "min-legal-vector-width"="0" ssp {
  call void @callee()
  ret void
}

define internal void @callee() "min-legal-vector-width"="256" sspstrong personality ptr @__gxx_personality_v0 {
  invoke void @use(ptr null) to label %normal unwind label %unwind
normal:
  ret void
unwind:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
}

; Most of the copy remains, with other alignments and a new array type.
; CHECK-LABEL: @split(
; CHECK:         alloca [48 x i8], align 8
; CHECK:         call void @llvm.memcpy.p0.p0.i64(ptr align 8 %{{.*}}, ptr align 4 %{{.*}}, i64 48, i1 false)
define i64 @split(ptr %p, ptr %q) {
  %a = alloca %pair, align 16
  call void @llvm.memcpy.p0.p0.i64(ptr align 16 %a, ptr align 4 %p, i64 56, i1 false)
  %rest = getelementptr i8, ptr %a, i64 16
  call void @llvm.memcpy.p0.p0.i64(ptr align 1 %q, ptr align 8 %rest, i64 40, i1 false)
  %x = load i64, ptr %a, align 16
  ret i64 %x
}

; Its array type is smaller than the one that was created before.
; CHECK-LABEL: @split_again(
; CHECK:         alloca [32 x i8], align 8
define i64 @split_again(ptr %p, ptr %q) {
  %a = alloca [40 x i8], align 16
  call void @llvm.memcpy.p0.p0.i64(ptr align 16 %a, ptr align 4 %p, i64 40, i1 false)
  %rest = getelementptr i8, ptr %a, i64 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 1 %q, ptr align 8 %rest, i64 32, i1 false)
  %x = load i64, ptr %a, align 16
  ret i64 %x
}

; CHECK-LABEL: @constants(
; CHECK:         and i64 %{{.*}}, -81985529216486896
define i64 @constants(i64 %x) {
  %a = lshr i64 %x, 4
  %b = shl i64 %a, 4
  %c = and i64 %b, -81985529216486896
  ret i64 %c
}

; Two functions use the metadata that only the callee had.
; CHECK-LABEL: @first(
; CHECK:         #dbg_value(i64 %0, ![[VAR:[0-9]+]],
; CHECK-LABEL: @second(
; CHECK:         #dbg_value(i64 %0, ![[VAR]],
define void @first(i64 %x) !dbg !4 {
  call void @described(i64 %x), !dbg !6
  ret void
}

define void @second(i64 %x) !dbg !5 {
  call void @described(i64 %x), !dbg !7
  ret void
}

define internal void @described(i64 %x) !dbg !8 {
    #dbg_value(i64 %x, !9, !DIExpression(), !10)
  ret void
}

; What LLVM's inliner notes at a call may name a function that goes.
; CHECK-LABEL: define void @history(
; CHECK-NEXT:    call void %0(){{$}}
define void @history(ptr %f) {
  call void @gone_history()
  call void %f(), !inline_history !{ptr @gone_history}
  ret void
}
define internal void @gone_history() {
  ret void
}

; CHECK: attributes #[[ATTRS]] = { sspstrong "min-legal-vector-width"="256" }

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DISubroutineType(types: !{null})
!4 = distinct !DISubprogram(name: "first", file: !1, line: 1, type: !3, spFlags: DISPFlagDefinition, unit: !0)
!5 = distinct !DISubprogram(name: "second", file: !1, line: 2, type: !3, spFlags: DISPFlagDefinition, unit: !0)
!6 = !DILocation(line: 1, scope: !4)
!7 = !DILocation(line: 2, scope: !5)
!8 = distinct !DISubprogram(name: "described", file: !1, line: 3, type: !3, spFlags: DISPFlagDefinition, unit: !0)
!9 = !DILocalVariable(name: "x", scope: !8, file: !1, line: 3)
!10 = !DILocation(line: 3, scope: !8)
