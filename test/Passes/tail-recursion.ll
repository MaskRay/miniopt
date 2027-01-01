; RUN: miniopt -verify -passes=tail-recursion -S %s -o - | FileCheck %s

declare void @use(ptr nocapture)
declare void @keep(ptr)
declare i32 @setjmp(ptr) returns_twice
declare i32 @__gxx_personality_v0(...)

; Two calls, one of which returns from its own block; %2 never changes, the slot
; stays in the entry.
; CHECK-LABEL: @plain
; CHECK-NEXT:    [[X:%.*]] = alloca i32
; CHECK-NEXT:    br label %[[LOOP:.*]]
; CHECK:       [[A:.*]]: {{.*}} preds
; CHECK-NEXT:    [[A1:%.*]] = add i32 [[P0:%.*]], 1
; CHECK-NEXT:    br label %[[LOOP]]
; CHECK:         br i1 {{.*}}, label %[[EXIT:.*]], label %[[B2:.*]]
; CHECK:       [[B2]]:
; CHECK-NEXT:    [[B3:%.*]] = sub i32 [[P1:%.*]], 1
; CHECK-NEXT:    br label %[[LOOP]]
; CHECK:       [[EXIT]]:
; CHECK-NEXT:    [[R:%.*]] = phi i32 [ [[P0]], %{{[0-9]+}} ]
; CHECK-NEXT:    ret i32 [[R]]
; CHECK:       [[LOOP]]:
; CHECK-NEXT:    [[P1]] = phi i32 [ %1, %3 ], [ [[P0]], %[[A]] ], [ [[B3]], %[[B2]] ]
; CHECK-NEXT:    [[P0]] = phi i32 [ %0, %3 ], [ [[A1]], %[[A]] ], [ [[P0]], %[[B2]] ]
; CHECK-NEXT:    store i32 [[P0]], ptr [[X]]
; CHECK-NEXT:    call void @use(ptr [[X]])
; CHECK-NEXT:    icmp slt i32 [[P0]], %2
define i32 @plain(i32 %0, i32 %1, i32 %2) {
  %x = alloca i32
  store i32 %0, ptr %x
  call void @use(ptr %x)
  %c = icmp slt i32 %0, %2
  br i1 %c, label %a, label %b
a:
  %a1 = add i32 %0, 1
  %a2 = call i32 @plain(i32 %a1, i32 %0, i32 %2)
  ret i32 %a2
b:
  %b1 = icmp eq i32 %1, 0
  br i1 %b1, label %exit, label %b2
b2:
  %b3 = sub i32 %1, 1
  %b4 = call i32 @plain(i32 %0, i32 %b3, i32 %2)
  %b5 = mul i32 %1, 3
  br label %exit
exit:
  %r = phi i32 [ %0, %b ], [ %b4, %b2 ]
  ret i32 %r
}

; The first call stays. The flags do not hold for the new order.
; CHECK-LABEL: @accumulate
; CHECK:         [[X:%.*]] = call i32 @accumulate(
; CHECK-NEXT:    [[S:%.*]] = add i32 [[X]], [[SUM:%.*]]
; CHECK-NEXT:    [[T:%.*]] = add i32 {{%.*}}, [[S]]
; CHECK-NEXT:    br label
; CHECK:         [[R:%.*]] = phi i32 [ 7, {{.*}} ]
; CHECK-NEXT:    [[R2:%.*]] = add i32 [[SUM]], [[R]]
; CHECK-NEXT:    ret i32 [[R2]]
; CHECK:         [[SUM]] = phi i32 [ 0, %1 ], [ [[T]], {{.*}} ]
define i32 @accumulate(i32 %0) {
  %c = icmp eq i32 %0, 0
  br i1 %c, label %exit, label %a
a:
  %n = sub i32 %0, 1
  %x = call i32 @accumulate(i32 %n)
  %y = call i32 @accumulate(i32 %n)
  %s = add nsw i32 %x, %y
  %t = add nuw i32 %0, %s
  br label %exit
exit:
  %r = phi i32 [ 7, %1 ], [ %t, %a ]
  ret i32 %r
}

; CHECK-LABEL: @and
; CHECK:         ret i8
; CHECK:         phi i8 [ -1, %1 ]
define i8 @and(i8 %0) {
  %c = icmp eq i8 %0, 0
  br i1 %c, label %exit, label %a
a:
  %n = sub i8 %0, 1
  %x = call i8 @and(i8 %n)
  %s = and i8 %x, %0
  ret i8 %s
exit:
  ret i8 7
}

; CHECK-LABEL: @forever
; CHECK:         [[P:%.*]] = phi ptr [ %0, %1 ], [ null, %2 ]
; CHECK-NEXT:    call void @keep(ptr [[P]])
; CHECK-NEXT:    br label %2
define void @forever(ptr %0) {
  call void @keep(ptr %0)
  call void @forever(ptr null)
  ret void
}

; A second accumulator would be needed for the product.
; CHECK-LABEL: @two_operators
; CHECK:         xor
; CHECK-NEXT:    br label
; CHECK:         call i32 @two_operators
; CHECK-NEXT:    mul
; CHECK-NEXT:    xor
; CHECK-NEXT:    ret i32
; CHECK:         phi i32 [ 0, %1 ]
define i32 @two_operators(i32 %0) {
  %n = sub i32 %0, 1
  %c = icmp slt i32 %0, 9
  br i1 %c, label %a, label %b
a:
  %x = call i32 @two_operators(i32 %n)
  %s = xor i32 %0, %x
  ret i32 %s
b:
  %d = icmp slt i32 %0, 99
  br i1 %d, label %b2, label %exit
b2:
  %y = call i32 @two_operators(i32 %n)
  %t = mul i32 %0, %y
  ret i32 %t
exit:
  ret i32 1
}

; Something after the call: a load, another use of the result, an operator that
; is not associative.
; CHECK-LABEL: @keep_after
; CHECK-COUNT-4: call i32 @keep_after
define i32 @keep_after(i32 %0, ptr %1) {
  switch i32 %0, label %a [ i32 1, label %b
                            i32 2, label %c
                            i32 3, label %d ]
a:
  %a1 = call i32 @keep_after(i32 1, ptr %1)
  %a2 = load i32, ptr %1
  %a3 = add i32 %a1, %a2
  ret i32 %a3
b:
  %b1 = call i32 @keep_after(i32 2, ptr %1)
  %b2 = add i32 %b1, %b1
  ret i32 %b2
c:
  %c1 = call i32 @keep_after(i32 3, ptr %1)
  %c2 = sub i32 %0, %c1
  ret i32 %c2
d:
  %d1 = call i32 @keep_after(i32 4, ptr %1)
  %d2 = add i32 %d1, 1
  ret i32 %d1
}

; The call may access a slot.
; CHECK-LABEL: define void @keep_slot
; CHECK:         call void @keep_slot
; CHECK-LABEL: define void @keep_captured
; CHECK:         call void @keep_captured
; CHECK-LABEL: define void @keep_size
; CHECK:         call void @keep_size
; CHECK-LABEL: define void @keep_byval
; CHECK:         call void @keep_byval
; CHECK-LABEL: define void @keep_setjmp
; CHECK:         call void @keep_setjmp
; CHECK-LABEL: define void @keep_setjmp_invoke
; CHECK:         call void @keep_setjmp_invoke
define void @keep_slot(ptr %0) {
  %x = alloca [2 x i32]
  %y = getelementptr i32, ptr %x, i64 1
  call void @keep_slot(ptr nocapture %y)
  ret void
}
define void @keep_captured(i32 %0) {
  %x = alloca i32
  call void @keep(ptr %x)
  call void @keep_captured(i32 1)
  ret void
}
define void @keep_size(i32 %0) {
  %x = alloca i32, i32 %0
  call void @use(ptr %x)
  call void @keep_size(i32 1)
  ret void
}
define void @keep_byval(ptr byval(i32) %0, ptr %1) {
  call void @keep_byval(ptr byval(i32) %1, ptr %1)
  ret void
}
define void @keep_setjmp(ptr %0, ptr %1) {
  %3 = call i32 @setjmp(ptr %0) returns_twice
  call void @keep_setjmp(ptr %1, ptr %0)
  ret void
}
define void @keep_setjmp_invoke(ptr %0, ptr %1) personality ptr @__gxx_personality_v0 {
  %3 = invoke i32 @setjmp(ptr %0) to label %next unwind label %unwind
next:
  call void @keep_setjmp_invoke(ptr %1, ptr %0)
  ret void
unwind:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
}

; CHECK-LABEL: define void @keep_variadic
; CHECK:         call void (i32, ...) @keep_variadic
; CHECK-LABEL: define void @keep_attribute
; CHECK:         call void @keep_attribute
; CHECK-LABEL: define void @keep_notail
; CHECK:         call void @keep_notail
define void @keep_variadic(i32 %0, ...) {
  call void (i32, ...) @keep_variadic(i32 1)
  ret void
}
define void @keep_attribute(i32 %0) "disable-tail-calls"="true" {
  call void @keep_attribute(i32 1)
  ret void
}
define void @keep_notail(i32 %0) {
  notail call void @keep_notail(i32 1)
  ret void
}
