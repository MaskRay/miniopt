; Passes create types in an order that is not that of the output, and the writer
; adds the array types that GEPs need: each op keeps its own type.
; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=sroa %t.bc -o - 2> %t.err | llvm-dis | FileCheck %s
; RUN: FileCheck --check-prefix=READER --allow-empty %s < %t.err
; READER-NOT: {{.}}

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare ptr @get()

; CHECK-LABEL: @split
; CHECK:         alloca [40 x i8]
; CHECK:         alloca [24 x i8]
; CHECK:         getelementptr [12 x i8]
define i32 @split(ptr %p, ptr %q, i64 %i) {
  %a = alloca { [5 x i64], i64, [3 x i64] }
  %b = getelementptr i8, ptr %a, i64 48
  call void @llvm.memcpy.p0.p0.i64(ptr %a, ptr %p, i64 40, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %b, ptr %q, i64 24, i1 false)
  %c = getelementptr i8, ptr %a, i64 40
  store i32 5, ptr %c
  %r = call ptr @get()
  %s = call ptr @get()
  call void @llvm.memcpy.p0.p0.i64(ptr %r, ptr %a, i64 40, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %b, i64 24, i1 false)
  %g = getelementptr { i32, i32, i32 }, ptr %p, i64 %i
  %v = load i32, ptr %g
  %x = load i32, ptr %c
  %y = add i32 %v, %x
  ret i32 %y
}
