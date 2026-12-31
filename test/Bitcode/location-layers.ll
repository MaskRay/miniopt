; A module whose locations have layers is not optimized, also if only those of debug
; records do.
; RUN: llvm-as %s -o %t.bc && miniopt %t.bc -o %t.1.bc 2>&1 | FileCheck %s --check-prefix=REPORT
; RUN: opt -passes=verify -S %t.1.bc | FileCheck %s

; REPORT: not optimized: layers of a location

; CHECK: #dbg_value(i32 %{{.*}}, !{{[0-9]+}}, !DIExpression(), ![[LOC:[0-9]+]])
; CHECK: ![[LOC]] = !DILocation(line: 2, column: 5, scope: !{{[0-9]+}}, irlayers: !{{[0-9]+}})

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

define void @f(i32 %x) !dbg !4 {
    #dbg_value(i32 %x, !6, !DIExpression(), !8)
  ret void, !dbg !9
}

; The nodes of the layers are those of the module.
define void @g(i32 %x) !dbg !12 {
    #dbg_value(i32 %x, !13, !DIExpression(), !14)
  ret void, !dbg !15
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3}
!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "/")
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = distinct !DISubprogram(name: "f", file: !1, line: 1, type: !5, unit: !0, spFlags: DISPFlagDefinition)
!5 = !DISubroutineType(types: !{null})
!6 = !DILocalVariable(name: "x", scope: !4, file: !1, line: 1, type: !7)
!7 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!8 = !DILocation(line: 2, column: 5, scope: !4, irlayers: !10)
!9 = !DILocation(line: 3, scope: !4)
!10 = !DILayerLocList(!11)
!11 = !DILayerLoc(line: 100, column: 10, file: !1, kind: "IntermediateIR")
!12 = distinct !DISubprogram(name: "g", file: !1, line: 4, type: !5, unit: !0, spFlags: DISPFlagDefinition)
!13 = !DILocalVariable(name: "x", scope: !12, file: !1, line: 4, type: !7)
!14 = !DILocation(line: 5, column: 5, scope: !12, irlayers: !10)
!15 = !DILocation(line: 6, scope: !12)
