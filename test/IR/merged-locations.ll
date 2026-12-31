; A store that replaces several gets a location in the innermost call that all were inlined with, and line 0 if their
; lines differ.
; RUN: miniopt -verify -passes=inline,simplifycfg %s -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s

; Both stores are in one function.
; CHECK-LABEL: define void @lines(
; CHECK:         store i32 {{.*}}, ptr %1, align 4, !dbg ![[LINES:[0-9]+]]
define void @lines(i1 %0, ptr %1) !dbg !5 {
  br i1 %0, label %t, label %f, !dbg !10
t:
  call void @use(), !dbg !11
  store i32 1, ptr %1, align 4, !dbg !11
  br label %e, !dbg !11
f:
  call void @use(), !dbg !12
  store i32 2, ptr %1, align 4, !dbg !12
  br label %e, !dbg !12
e:
  ret void, !dbg !10
}

; The stores of two calls of @set, at different lines of @calls.
; CHECK-LABEL: define void @calls(
; CHECK:         store i32 {{.*}}, ptr %1, align 4, !dbg ![[CALLS:[0-9]+]]
define void @calls(i1 %0, ptr %1) !dbg !6 {
  br i1 %0, label %t, label %f, !dbg !13
t:
  call void @use(), !dbg !14
  call void @set(ptr %1, i32 1), !dbg !14
  br label %e, !dbg !14
f:
  call void @use(), !dbg !15
  call void @set(ptr %1, i32 2), !dbg !15
  br label %e, !dbg !15
e:
  ret void, !dbg !13
}

; A copy of @lines keeps the merged location.
; CHECK-LABEL: define void @copy(
; CHECK:         store i32 {{.*}}, ptr %1, align 4, !dbg ![[COPY:[0-9]+]]
define void @copy(i1 %0, ptr %1) !dbg !7 {
  call void @lines(i1 %0, ptr %1), !dbg !16
  ret void, !dbg !16
}

; The first two stores have the same line. One of the last three has another line.
; CHECK-LABEL: define void @same_line(
; CHECK:         store i32 {{.*}}, ptr %1, align 4, !dbg ![[SAME:[0-9]+]]
; CHECK:         store i32 3, ptr %1, align 4, !dbg ![[THREE:[0-9]+]]
define void @same_line(i1 %0, ptr %1, i32 %2) !dbg !20 {
  br i1 %0, label %t, label %f, !dbg !21
t:
  call void @use(), !dbg !21
  store i32 1, ptr %1, align 4, !dbg !22
  br label %e, !dbg !21
f:
  call void @use(), !dbg !21
  store i32 2, ptr %1, align 4, !dbg !23
  br label %e, !dbg !21
e:
  call void @use(), !dbg !21
  switch i32 %2, label %a [ i32 1, label %b
                            i32 2, label %c ], !dbg !21
a:
  call void @use(), !dbg !21
  store i32 3, ptr %1, align 4, !dbg !22
  br label %d, !dbg !21
b:
  call void @use(), !dbg !21
  store i32 3, ptr %1, align 4, !dbg !21
  br label %d, !dbg !21
c:
  call void @use(), !dbg !21
  store i32 3, ptr %1, align 4, !dbg !23
  br label %d, !dbg !21
d:
  ret void, !dbg !21
}

; The input has inlined @set already.
; CHECK-LABEL: define void @inlined(
; CHECK:         store i32 {{.*}}, ptr %1, align 4, !dbg ![[INLINED:[0-9]+]]
define void @inlined(i1 %0, ptr %1) !dbg !24 {
  br i1 %0, label %t, label %f, !dbg !25
t:
  call void @use(), !dbg !25
  store i32 1, ptr %1, align 4, !dbg !26
  br label %e, !dbg !25
f:
  call void @use(), !dbg !25
  store i32 2, ptr %1, align 4, !dbg !27
  br label %e, !dbg !25
e:
  ret void, !dbg !25
}

define internal void @set(ptr %0, i32 %1) !dbg !8 {
  store i32 %1, ptr %0, align 4, !dbg !17
  ret void, !dbg !17
}
declare void @use()

; CHECK-DAG: ![[LINES]] = !DILocation(line: 0, scope: ![[F:[0-9]+]])
; CHECK-DAG: ![[F]] = distinct !DISubprogram(name: "lines"
; CHECK-DAG: ![[CALLS]] = !DILocation(line: 0, scope: ![[G:[0-9]+]])
; CHECK-DAG: ![[G]] = distinct !DISubprogram(name: "calls"
; CHECK-DAG: ![[COPY]] = !DILocation(line: 0, scope: ![[F]], inlinedAt: ![[AT:[0-9]+]])
; CHECK-DAG: ![[AT]] = distinct !DILocation(line: 16, scope: ![[H:[0-9]+]])
; CHECK-DAG: ![[H]] = distinct !DISubprogram(name: "copy"
; CHECK-DAG: ![[SAME]] = !DILocation(line: 22, scope: ![[S:[0-9]+]])
; CHECK-DAG: ![[THREE]] = !DILocation(line: 0, scope: ![[S]])
; CHECK-DAG: ![[S]] = distinct !DISubprogram(name: "same_line"
; CHECK-DAG: ![[INLINED]] = !DILocation(line: 0, scope: ![[SET:[0-9]+]], inlinedAt: !{{[0-9]+}})
; CHECK-DAG: ![[SET]] = distinct !DISubprogram(name: "set"
!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DISubroutineType(types: !4)
!4 = !{null}
!5 = distinct !DISubprogram(name: "lines", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!6 = distinct !DISubprogram(name: "calls", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!7 = distinct !DISubprogram(name: "copy", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!8 = distinct !DISubprogram(name: "set", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!10 = !DILocation(line: 10, scope: !5)
!11 = !DILocation(line: 11, scope: !5)
!12 = !DILocation(line: 12, scope: !5)
!13 = !DILocation(line: 13, scope: !6)
!14 = !DILocation(line: 14, scope: !6)
!15 = !DILocation(line: 15, scope: !6)
!16 = !DILocation(line: 16, scope: !7)
!17 = !DILocation(line: 17, scope: !8)
!20 = distinct !DISubprogram(name: "same_line", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!21 = !DILocation(line: 21, scope: !20)
!22 = !DILocation(line: 22, column: 3, scope: !20)
!23 = !DILocation(line: 22, column: 9, scope: !20)
!24 = distinct !DISubprogram(name: "inlined", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!25 = !DILocation(line: 25, scope: !24)
!26 = !DILocation(line: 17, scope: !8, inlinedAt: !28)
!27 = !DILocation(line: 18, scope: !8, inlinedAt: !28)
!28 = distinct !DILocation(line: 28, scope: !24)
