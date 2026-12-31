; Bitcode that LLVM's verifier rejects.
; RUN: llvm-as -disable-verify %s -o %t.bc
; RUN: miniopt %t.bc -o /dev/null 2>&1 | FileCheck %s

; CHECK:      not optimized: malformed branch
define void @f() {
entry:
  br label %entry
}
