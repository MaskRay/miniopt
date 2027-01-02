; A GEP becomes byte offsets and scaled indices, in the order of its indices.
; RUN: miniopt -verify -S %s -o - | FileCheck %s

target datalayout = "e-i64:64"
%s = type { i32, [3 x { i16, i64 }] }

; CHECK-LABEL: @f
; CHECK-NEXT: [[A:%.*]] = getelementptr inbounds [56 x i8], ptr %0, i64 %1
; CHECK-NEXT: [[B:%.*]] = getelementptr inbounds i8, ptr [[A]], i64 8
; CHECK-NEXT: [[C:%.*]] = getelementptr inbounds [16 x i8], ptr [[B]], i64 %1
; CHECK-NEXT: [[D:%.*]] = getelementptr inbounds i8, ptr [[C]], i64 8
; CHECK-NEXT: ret ptr [[D]]
define ptr @f(ptr %0, i64 %1) {
  %3 = getelementptr inbounds %s, ptr %0, i64 %1, i32 1, i64 %1, i32 1
  ret ptr %3
}

; CHECK-LABEL: @narrow_index
; CHECK-NEXT: [[A:%.*]] = sext i32 %1 to i64
; CHECK-NEXT: [[B:%.*]] = getelementptr [8 x i8], ptr %0, i64 [[A]]
; CHECK-NEXT: ret ptr [[B]]
define ptr @narrow_index(ptr %0, i32 %1) {
  %3 = getelementptr ptr, ptr %0, i32 %1
  ret ptr %3
}

; CHECK-LABEL: @zero
; CHECK-NEXT: ret ptr %0
define ptr @zero(ptr %0) {
  %2 = getelementptr %s, ptr %0, i64 0, i32 0
  ret ptr %2
}

; or disjoint x, y => add nuw nsw x, y
; CHECK-LABEL: @or_disjoint
; CHECK-NEXT: [[A:%.*]] = and i32 %0, -8
; CHECK-NEXT: [[B:%.*]] = add nuw nsw i32 [[A]], 3
; CHECK-NEXT: [[C:%.*]] = or i32 [[B]], %0
; CHECK-NEXT: ret i32 [[C]]
define i32 @or_disjoint(i32 %0) {
  %a = and i32 %0, -8
  %b = or disjoint i32 %a, 3
  %c = or i32 %b, %0
  ret i32 %c
}

; The offsets do not fit in one 64-bit integer.
; CHECK-LABEL: @overflow
; CHECK-NEXT: [[A:%.*]] = getelementptr i8, ptr %0, i64 9223372036854775807
; CHECK-NEXT: [[B:%.*]] = getelementptr i8, ptr [[A]], i64 9223372036854775807
; CHECK-NEXT: ret ptr [[B]]
define ptr @overflow(ptr %0) {
  %2 = getelementptr [0 x i8], ptr %0, i64 0, i64 9223372036854775807
  %3 = getelementptr i8, ptr %2, i64 9223372036854775807
  ret ptr %3
}

; An assumption may be dropped.
; CHECK-LABEL: @assume
; CHECK-NEXT: ret void
define void @assume(ptr %p) {
  call void @llvm.assume(i1 true) [ "align"(ptr %p, i64 8) ]
  ret void
}

; Unreachable blocks and the phi entries for them disappear; phis whose entries
; are in another order keep their values.
; CHECK-LABEL: @phis
; CHECK:      phi i32 [ 1, %2 ], [ 2, %1 ]
; CHECK-NEXT: phi i32 [ 3, %2 ], [ 4, %1 ]
; CHECK-NOT:  add
define i32 @phis(i1 %0) {
  br i1 %0, label %a, label %b
a:
  br label %b
dead:
  %d = add i32 %d, 1
  br label %b
b:
  %x = phi i32 [ 1, %a ], [ %d, %dead ], [ 2, %1 ]
  %y = phi i32 [ 4, %1 ], [ 3, %a ], [ %d, %dead ]
  %z = mul i32 %x, %y
  ret i32 %z
}
