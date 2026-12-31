; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=loop-rotate -S %t.bc -o - | FileCheck %s

declare void @use(i32)
declare i1 @test(i32)
declare void @once(i32) noduplicate
declare void @llvm.experimental.noalias.scope.decl(metadata)

; The first test is in the preheader, without the phi. What does not change is
; there only, also if it may trap. The loop gets a new preheader.
; CHECK-LABEL: @basic
; CHECK-NEXT:    [[D:%.*]] = udiv i32 %0, %1
; CHECK-NEXT:    [[C:%.*]] = icmp slt i32 0, [[D]]
; CHECK-NEXT:    br i1 [[C]], label %[[PRE:.*]], label %[[EXIT:.*]], !prof ![[W:[0-9]+]]
; CHECK:       [[TEST:.*]]:
; CHECK-NEXT:    [[I:%.*]] = phi i32 [ [[I2:%.*]], %[[BODY:.*]] ]
; CHECK-NEXT:    [[C2:%.*]] = icmp slt i32 [[I]], [[D]]
; CHECK-NEXT:    br i1 [[C2]], label %[[BODY]], label %[[EXIT]], !prof ![[W]]
; CHECK:       [[BODY]]:
; CHECK-NEXT:    [[B:%.*]] = phi i32 [ 0, %[[PRE]] ], [ [[I]], %[[TEST]] ]
; CHECK-NEXT:    call void @use(i32 [[B]])
; CHECK-NEXT:    [[I2]] = add i32 [[B]], 1
; CHECK-NEXT:    br label %[[TEST]]
; CHECK:       [[EXIT]]:
; CHECK-NEXT:    [[E:%.*]] = phi i32 [ [[I]], %[[TEST]] ], [ 0, %2 ]
; CHECK-NEXT:    ret i32 [[E]]
; CHECK:       [[PRE]]:
; CHECK-NEXT:    br label %[[BODY]]
define i32 @basic(i32 %0, i32 %1) {
  br label %test
test:
  %i = phi i32 [ 0, %2 ], [ %i2, %body ]
  %d = udiv i32 %0, %1
  %c = icmp slt i32 %i, %d
  br i1 %c, label %body, label %exit, !prof !3
body:
  call void @use(i32 %i)
  %i2 = add i32 %i, 1
  br label %test
exit:
  ret i32 %i
}

; The loop is entered for sure: only the test at the bottom leaves it. A load is
; copied, since the body may write.
; CHECK-LABEL: @entered
; CHECK-NEXT:    load i32, ptr %0
; CHECK-NEXT:    br label %[[BODY:.*]]
; CHECK:         load i32, ptr %0
; CHECK-NEXT:    icmp slt i32 [[I:%.*]], 9
; CHECK:       [[BODY]]:
; CHECK:         ret i32 [[I]]
define i32 @entered(ptr %0) {
  br label %test
test:
  %i = phi i32 [ 0, %1 ], [ %i2, %body ]
  %l = load i32, ptr %0
  %c = icmp slt i32 %i, 9
  br i1 %c, label %body, label %exit
body:
  call void @use(i32 %l)
  %i2 = add i32 %i, 1
  br label %test
exit:
  ret i32 %i
}

; The value of the header meets that of the first iteration in the body, at the
; first exit and after both exits. A call is copied.
; CHECK-LABEL: @exits
; CHECK-NEXT:    [[T0:%.*]] = call i1 @test(i32 7)
; CHECK:         [[I:%.*]] = phi i32
; CHECK-NEXT:    [[T1:%.*]] = call i1 @test(i32 [[I]])
; CHECK:         [[B:%.*]] = phi i32 [ 7, {{.*}} ], [ [[I]], {{.*}} ]
; CHECK-NEXT:    br i1 %0
; CHECK:         add i32 [[B]], 1
; CHECK:         [[ET:%.*]] = phi i1 [ [[T1]], {{.*}} ], [ [[T0]], %1 ]
; CHECK-NEXT:    [[E:%.*]] = phi i32 [ [[I]], {{.*}} ], [ 7, %1 ]
; CHECK-NEXT:    call void @use(i32 [[E]])
; CHECK-NEXT:    select i1 [[ET]], i32 [[E]], i32 3
; CHECK:         [[J:%.*]] = phi i32 [ [[E]], {{.*}} ], [ [[B]], {{.*}} ]
; CHECK-NEXT:    [[P:%.*]] = phi i32 [ 5, {{.*}} ], [ [[B]], {{.*}} ]
; CHECK-NEXT:    xor i32 [[J]], [[P]]
define i32 @exits(i1 %0) {
  br label %test
test:
  %i = phi i32 [ 7, %1 ], [ %i2, %latch ]
  %t = call i1 @test(i32 %i)
  br i1 %t, label %body, label %early
body:
  br i1 %0, label %latch, label %join
latch:
  %i2 = add i32 %i, 1
  br label %test
early:
  call void @use(i32 %i)
  %z = select i1 %t, i32 %i, i32 3
  call void @use(i32 %z)
  br label %join
join:
  %p = phi i32 [ 5, %early ], [ %i, %body ]
  %r = xor i32 %i, %p
  ret i32 %r
}

; The first test of the inner loop uses a value of the outer header, which has
; two definitions afterwards.
; CHECK-LABEL: @nest
; CHECK:         [[I:%.*]] = phi i32
; CHECK-NEXT:    icmp ult i32 [[I]], %0
; CHECK:         [[OUT:%.*]] = phi i32 [ 0, {{.*}} ], [ [[I]], {{.*}} ]
; CHECK-NEXT:    icmp ult i32 [[OUT]], %0
; CHECK:         [[J:%.*]] = phi i32
; CHECK-NEXT:    icmp ult i32 [[J]], %0
; CHECK:         [[K:%.*]] = phi i32 [ [[OUT]], {{.*}} ], [ [[J]], {{.*}} ]
; CHECK-NEXT:    call void @use(i32 [[K]])
define void @nest(i32 %0) {
  br label %outer
outer:
  %i = phi i32 [ 0, %1 ], [ %i2, %next ]
  %c = icmp ult i32 %i, %0
  br i1 %c, label %pre, label %exit
pre:
  br label %inner
inner:
  %j = phi i32 [ %i, %pre ], [ %j2, %body ]
  %d = icmp ult i32 %j, %0
  br i1 %d, label %body, label %next
body:
  call void @use(i32 %j)
  %j2 = add i32 %j, 1
  br label %inner
next:
  %i2 = add i32 %i, 1
  br label %outer
exit:
  ret void
}

; Must not be copied, or needs no copy: its latch leaves the loop.
; CHECK-LABEL: @kept
; CHECK-COUNT-1: call void @once
; CHECK-COUNT-1: call void @llvm.experimental.noalias.scope.decl
; CHECK-COUNT-1: call i1 @test
; CHECK-NOT:     call
; CHECK:       }
define void @kept(i1 %0) {
  br label %a
a:
  call void @once(i32 1)
  br i1 %0, label %a2, label %b
a2:
  br label %a
b:
  call void @llvm.experimental.noalias.scope.decl(metadata !0)
  br i1 %0, label %b2, label %c
b2:
  br label %b
c:
  %t = call i1 @test(i32 1)
  br i1 %t, label %c2, label %exit
c2:
  br i1 %0, label %c, label %exit
exit:
  ret void
}

!0 = !{!1}
!1 = distinct !{!1, !2}
!2 = distinct !{!2}
!3 = !{!"branch_weights", i32 9, i32 1}
