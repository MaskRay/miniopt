; RUN: miniopt -verify -passes=lower-expect -S %s -o - | FileCheck %s

declare void @use(i32)
declare i64 @llvm.expect.i64(i64, i64)
declare i1 @llvm.expect.i1(i1, i1)
declare i32 @llvm.expect.with.probability.i32(i32, i32, double)

; If 5 is expected, a comparison with 5 is likely true and one with 7 is likely false. sgt says nothing.
; CHECK-LABEL: @compared(
; CHECK-NEXT:    %[[C:.*]] = icmp ne i64 %0, 0
; CHECK-NEXT:    br i1 %[[C]], label %{{.*}}, label %{{.*}}, !prof ![[UNLIKELY:[0-9]+]]
; CHECK:         icmp eq i64 %0, 5
; CHECK-NEXT:    br {{.*}}, !prof ![[LIKELY:[0-9]+]]
; CHECK:         icmp eq i64 %0, 7
; CHECK-NEXT:    br {{.*}}, !prof ![[UNLIKELY]]
; CHECK:         icmp sgt i64 %0, 5
; CHECK-NEXT:    br i1 %{{[0-9]+}}, label %{{[0-9]+}}, label %{{[0-9]+}}{{$}}
define void @compared(i64 %0) {
  %x = call i64 @llvm.expect.i64(i64 %0, i64 0)
  %c = icmp ne i64 %x, 0
  br i1 %c, label %a, label %exit
a:
  %y = call i64 @llvm.expect.i64(i64 %0, i64 5)
  %d = icmp eq i64 %y, 5
  br i1 %d, label %b, label %exit
b:
  %e = icmp eq i64 %y, 7
  br i1 %e, label %c1, label %exit
c1:
  %f = icmp sgt i64 %y, 5
  br i1 %f, label %d1, label %exit
d1:
  call void @use(i32 1)
  br label %exit
exit:
  ret void
}

; CHECK-LABEL: @direct(
; CHECK-NEXT:    br i1 %0, label %{{.*}}, label %{{.*}}, !prof ![[LIKELY]]
; CHECK:         br i1 %1, label %{{.*}}, label %{{.*}}, !prof ![[UNLIKELY]]
; CHECK:         icmp ne i32 %2, 1
; CHECK-NEXT:    br {{.*}}, !prof ![[QUARTER:[0-9]+]]
define void @direct(i1 %0, i1 %1, i32 %2) {
  %x = call i1 @llvm.expect.i1(i1 %0, i1 true)
  br i1 %x, label %a, label %exit
a:
  %y = call i1 @llvm.expect.i1(i1 %1, i1 false)
  br i1 %y, label %b, label %exit
b:
  %z = call i32 @llvm.expect.with.probability.i32(i32 %2, i32 1, double 0.75)
  %c = icmp ne i32 %z, 1
  br i1 %c, label %c1, label %exit
c1:
  call void @use(i32 1)
  br label %exit
exit:
  ret void
}

; !(%0 && %1 && %2) is expected to be false, so each operand is likely true, except %1, which has its own llvm.expect.
; CHECK-LABEL: @both(
; CHECK-NEXT:    br i1 %0, label %{{.*}}, label %{{.*}}, !prof ![[LIKELY]]
; CHECK:         br i1 %1, label %{{.*}}, label %{{.*}}, !prof ![[UNLIKELY]]
; CHECK:         xor i1 %2, true
; CHECK-NEXT:    br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof ![[UNLIKELY]]
; CHECK:         phi i1
; CHECK-NEXT:    %[[N:.*]] = xor i1 %{{.*}}, true
; CHECK-NEXT:    %[[Z:.*]] = zext i1 %[[N]] to i64
; CHECK-NEXT:    %[[C:.*]] = icmp ne i64 %[[Z]], 0
; CHECK-NEXT:    br i1 %[[C]], label %{{.*}}, label %{{.*}}, !prof ![[UNLIKELY]]
define void @both(i1 %0, i1 %1, i1 %2) {
  br i1 %0, label %a, label %join
a:
  %e = call i1 @llvm.expect.i1(i1 %1, i1 false)
  br i1 %e, label %b, label %join
b:
  %not = xor i1 %2, true
  br i1 %not, label %join, label %c
c:
  br label %join
join:
  %p = phi i1 [ false, %3 ], [ false, %a ], [ false, %b ], [ true, %c ]
  %n = xor i1 %p, true
  %z = zext i1 %n to i64
  %x = call i64 @llvm.expect.i64(i64 %z, i64 0)
  %d = icmp ne i64 %x, 0
  br i1 %d, label %t, label %exit
t:
  call void @use(i32 1)
  br label %exit
exit:
  ret void
}

; The entry leads to the phi with the expected value -1, so its branch gets no probability.
; CHECK-LABEL: @minus_one(
; CHECK-NEXT:    br i1 %0, label %{{[0-9]+}}, label %{{[0-9]+}}{{$}}
define i64 @minus_one(i1 %0, i32 %1) {
  br i1 %0, label %a, label %b
a:
  br label %b
b:
  %p = phi i32 [ 1, %a ], [ -1, %2 ]
  %s = sext i32 %p to i64
  %x = call i64 @llvm.expect.i64(i64 %s, i64 -1)
  ret i64 %x
}

; CHECK-DAG: ![[LIKELY]] = !{!"branch_weights", i32 2146410442, i32 1073206}
; CHECK-DAG: ![[UNLIKELY]] = !{!"branch_weights", i32 1073206, i32 2146410442}
; CHECK-DAG: ![[QUARTER]] = !{!"branch_weights", i32 536870912, i32 1610612736}
