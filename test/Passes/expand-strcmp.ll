; RUN: miniopt -verify -passes=expand-strcmp -S %s -o - | FileCheck %s

@ab = private constant [3 x i8] c"ab\00"
@abc = private constant [4 x i8] c"abc\00"
@long = private constant [5 x i8] c"long\00"
@no_nul = private constant [2 x i8] c"no"

declare i32 @strcmp(ptr, ptr)
declare i32 @strncmp(ptr, ptr, i64)

; The second byte is read only if the first is equal. The constant may be on either side.
; CHECK-LABEL: @equal(
; CHECK-NEXT:    [[A:%.*]] = load i8, ptr %0
; CHECK-NEXT:    [[C:%.*]] = icmp ne i8 [[A]], 97
; CHECK-NEXT:    br i1 [[C]], label %[[END:.*]], label %[[SECOND:.*]]
; CHECK:       [[END]]:
; CHECK-NEXT:    [[P:%.*]] = phi i1 [ true, %1 ], [ true, %[[SECOND]] ], [ [[N:%.*]], %[[THIRD:.*]] ]
; CHECK-NEXT:    [[E:%.*]] = xor i1 [[P]], true
; CHECK-NEXT:    ret i1 [[E]]
; CHECK:       [[SECOND]]:
; CHECK-NEXT:    [[G:%.*]] = getelementptr inbounds i8, ptr %0, i64 1
; CHECK-NEXT:    [[B:%.*]] = load i8, ptr [[G]]
; CHECK-NEXT:    [[D:%.*]] = icmp ne i8 [[B]], 98
; CHECK-NEXT:    br i1 [[D]], label %[[END]], label %[[THIRD]]
; CHECK:       [[THIRD]]:
; CHECK-NEXT:    [[H:%.*]] = getelementptr inbounds i8, ptr %0, i64 2
; CHECK-NEXT:    [[Z:%.*]] = load i8, ptr [[H]]
; CHECK-NEXT:    [[N]] = icmp ne i8 [[Z]], 0
; CHECK-NEXT:    br label %[[END]]
define i1 @equal(ptr %0) {
  %x = call i32 @strcmp(ptr @ab, ptr %0)
  %c = icmp eq i32 %x, 0
  ret i1 %c
}

; Only one byte counts.
; CHECK-LABEL: @prefix(
; CHECK-NEXT:    [[A:%.*]] = load i8, ptr %0
; CHECK-NEXT:    [[C:%.*]] = icmp ne i8 [[A]], 108
; CHECK-NEXT:    br label %[[END:.*]]
; CHECK:       [[END]]:
; CHECK-NEXT:    [[P:%.*]] = phi i1 [ [[C]], %1 ]
; CHECK-NEXT:    ret i1 [[P]]
define i1 @prefix(ptr %0) {
  %x = call i32 @strncmp(ptr %0, ptr @long, i64 1)
  %c = icmp ne i32 %x, 0
  ret i1 %c
}

; The limit of strncmp is behind the null byte. Four bytes are not too many.
; CHECK-LABEL: @limit(
; CHECK-NOT:     call
; CHECK-COUNT-4: load i8
; CHECK-NOT:     load
; CHECK:       }
define i1 @limit(ptr %0) {
  %x = call i32 @strncmp(ptr %0, ptr @abc, i64 9)
  %c = icmp eq i32 %x, 0
  ret i1 %c
}

; Five bytes, no byte, an unknown limit, no constant, no null byte; other uses than comparisons with 0 by == or !=.
; CHECK-LABEL: @keep(
; CHECK-COUNT-8: call i32 @str
; CHECK:         ret i32
define i32 @keep(ptr %0, ptr %1, i64 %2, ptr %3) {
  %a = call i32 @strcmp(ptr %0, ptr @long)
  %a0 = icmp eq i32 %a, 0
  store volatile i1 %a0, ptr %3
  %b = call i32 @strncmp(ptr %0, ptr @ab, i64 0)
  %b0 = icmp eq i32 %b, 0
  store volatile i1 %b0, ptr %3
  %c = call i32 @strncmp(ptr %0, ptr @ab, i64 %2)
  %c0 = icmp eq i32 %c, 0
  store volatile i1 %c0, ptr %3
  %d = call i32 @strcmp(ptr %0, ptr %1)
  %d0 = icmp eq i32 %d, 0
  store volatile i1 %d0, ptr %3
  %e = call i32 @strcmp(ptr %0, ptr @no_nul)
  %e0 = icmp eq i32 %e, 0
  store volatile i1 %e0, ptr %3
  %f = call i32 @strcmp(ptr %0, ptr @ab)
  %f0 = icmp slt i32 %f, 0
  store volatile i1 %f0, ptr %3
  %g = call i32 @strcmp(ptr %0, ptr @ab)
  %g0 = icmp eq i32 %g, 1
  store volatile i1 %g0, ptr %3
  %h = call i32 @strcmp(ptr %0, ptr @ab)
  %h0 = or i32 %h, 0
  ret i32 %h0
}
