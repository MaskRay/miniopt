; Types, scopes and TBAA nodes that name themselves end no search.
; RUN: llvm-as %s -o %t.bc
; RUN: miniopt -verify -passes=inline,gvn %t.bc -o %t.1.bc 2>&1 | FileCheck %s --check-prefix=REPORT --allow-empty
; RUN: opt -passes=verify -S %t.1.bc | FileCheck %s
; RUN: sed 's/^;BAD//' %s | llvm-as -disable-verify -o %t.2.bc
; RUN: miniopt -verify -passes=inline,gvn %t.2.bc -o /dev/null 2>&1 | FileCheck %s --check-prefix=REPORT --allow-empty

; REPORT-NOT: {{.}}

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @use()

; CHECK-LABEL: define void @type(
; CHECK-NEXT:    #dbg_value(ptr %0, !{{[0-9]+}}, !DIExpression(),
define void @type(ptr %p) !dbg !4 {
    #dbg_value(ptr %p, !6, !DIExpression(), !9)
  ret void, !dbg !9
}

; LLVM's verifier rejects the rest.
;BAD define void @scope(i1 %c) !dbg !10 {
;BAD   call void @loop(i1 %c), !dbg !11
;BAD   ret void, !dbg !11
;BAD }
;BAD
;BAD define internal void @loop(i1 %c) !dbg !12 {
;BAD entry:
;BAD   br label %header, !dbg !13
;BAD header:
;BAD   call void @use(), !dbg !13
;BAD   br i1 %c, label %header, label %exit, !dbg !13, !llvm.loop !14
;BAD exit:
;BAD   ret void, !dbg !13
;BAD }
;BAD
;BAD define i32 @tbaa(ptr %p) {
;BAD   %x = load i32, ptr %p, !tbaa !20
;BAD   ret i32 %x
;BAD }
;BAD !20 = !{!21, !21, i64 0}
;BAD !21 = distinct !{!"int", !22, i64 0}
;BAD !22 = distinct !{!"char", !21, i64 0}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3}
!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "/")
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = distinct !DISubprogram(name: "type", file: !1, line: 1, type: !5, unit: !0, spFlags: DISPFlagDefinition)
!5 = !DISubroutineType(types: !{null})
!6 = !DILocalVariable(name: "x", scope: !4, file: !1, line: 1, type: !7)
!7 = distinct !DIDerivedType(tag: DW_TAG_typedef, name: "t", baseType: !8)
!8 = distinct !DIDerivedType(tag: DW_TAG_const_type, baseType: !7)
!9 = !DILocation(line: 1, scope: !4)
;BAD !10 = distinct !DISubprogram(name: "scope", file: !1, line: 2, type: !5, unit: !0, spFlags: DISPFlagDefinition)
;BAD !11 = !DILocation(line: 2, scope: !10)
;BAD !12 = distinct !DISubprogram(name: "loop", file: !1, line: 3, type: !5, unit: !0, spFlags: DISPFlagDefinition)
;BAD !13 = !DILocation(line: 3, scope: !12)
;BAD !14 = distinct !{!14, !15, !18}
;BAD !15 = !DILocation(line: 4, scope: !16)
;BAD !16 = distinct !DILexicalBlock(scope: !17, file: !1, line: 4)
;BAD !17 = distinct !DILexicalBlock(scope: !16, file: !1, line: 5)
;BAD !18 = !{!"llvm.loop.mustprogress"}
