; A module comes back unchanged if some function is not supported.
; RUN: miniopt -verify -threads=2 -passes=inline,sroa -S %s -o - 2> %t.err | FileCheck %s
; RUN: FileCheck --check-prefix=REPORT %s < %t.err

; REPORT: miniopt: {{.*}}.ll: not optimized: operand bundle

declare void @g()

; CHECK-LABEL: @bundle
; CHECK: call void @g() [ "deopt"() ]
define void @bundle() {
  call void @g() [ "deopt"() ]
  ret void
}

; CHECK-LABEL: @f
; CHECK-NEXT: alloca i32
define void @f(i32 %0) {
  %a = alloca i32
  store i32 %0, ptr %a
  ret void
}
