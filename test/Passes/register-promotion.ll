; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=register-promotion -S %t.bc -o - | FileCheck %s

declare i1 @reads(ptr nocapture) nounwind willreturn memory(argmem: read)
declare i1 @writes(ptr nocapture) nounwind willreturn memory(argmem: readwrite)
declare void @may_exit() memory(none)
declare void @may_free()
declare void @llvm.memcpy.p0.p0.i64(ptr noalias, ptr noalias, i64, i1)

; Two sums; the exit has a predecessor outside of the loop.
; CHECK-LABEL: @sums
; CHECK:         [[B:%.*]] = load float, ptr %1, align 4, !tbaa
; CHECK-NEXT:    [[A:%.*]] = load i32, ptr %0, align 4, !tbaa [[INT:!.*]]
; CHECK-NEXT:    br label %[[LOOP:.*]]
; CHECK:       [[LOOP]]:
; CHECK-NEXT:    [[S:%.*]] = phi float [ [[B]], {{.*}} ], [ [[S2:%.*]], %[[LOOP]] ]
; CHECK-NEXT:    [[I:%.*]] = phi i32 [ [[A]], {{.*}} ], [ [[I2:%.*]], %[[LOOP]] ]
; CHECK-NEXT:    [[I2]] = add i32 [[I]], 1
; CHECK-NEXT:    [[S2]] = fadd float [[S]], 1.0
; CHECK-NEXT:    icmp
; CHECK-NEXT:    br i1 {{.*}}, label %[[LOOP]], label %[[NEW:.*]]
; CHECK:         ret void
; CHECK:       [[NEW]]:
; CHECK-NEXT:    store i32 [[I2]], ptr %0, align 4, !tbaa [[INT]]
; CHECK-NEXT:    store float [[S2]], ptr %1, align 4, !tbaa
; CHECK-NEXT:    br label
define void @sums(ptr %0, ptr %1, i1 %2) {
  br i1 %2, label %pre, label %exit
pre:
  br label %loop
loop:
  %i = load i32, ptr %0, align 4, !tbaa !1
  %i2 = add i32 %i, 1
  store i32 %i2, ptr %0, align 4, !tbaa !1
  %s = load float, ptr %1, align 4, !tbaa !4
  %s2 = fadd float %s, 1.0
  store float %s2, ptr %1, align 4, !tbaa !4
  %c = icmp slt i32 %i2, 9
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; Out of both loops, in two rounds. The accesses have different tags.
; CHECK-LABEL: @nest
; CHECK-NEXT:    [[A:%.*]] = load i32, ptr %0, align 4{{$}}
; CHECK-NEXT:    br label
; CHECK-NOT:     load
; CHECK-NOT:     store
; CHECK:         [[I2:%.*]] = add
; CHECK-NOT:     load
; CHECK:         store i32 [[I2]], ptr %0, align 4{{$}}
; CHECK-NEXT:    ret void
define void @nest(ptr %0, i1 %1, i1 %2) {
  br label %outer
outer:
  br label %inner
inner:
  %i = load i32, ptr %0, align 4
  %i2 = add i32 %i, 1
  store i32 %i2, ptr %0, align 4, !tbaa !1
  br i1 %1, label %inner, label %next
next:
  br i1 %2, label %outer, label %exit
exit:
  ret void
}

; A slot of this function: neither a store that may not run nor a call that may
; not return matters. The branch around the store becomes a select.
; CHECK-LABEL: @local
; CHECK:         call void @may_exit()
; CHECK-NOT:     store
; CHECK:         [[V:%.*]] = select i1 %0, i32 1, i32
; CHECK-NEXT:    br i1 %1
; CHECK:         store i32 [[V]], ptr
; CHECK-NEXT:    call i1 @reads
define i1 @local(i1 %0, i1 %1) {
  %x = alloca [4 x i32], align 4
  store i32 0, ptr %x, align 4
  br label %loop
loop:
  call void @may_exit()
  br i1 %0, label %a, label %b
a:
  store i32 1, ptr %x, align 4
  br label %b
b:
  br i1 %1, label %loop, label %exit
exit:
  %r = call i1 @reads(ptr %x)
  ret i1 %r
}

; A store that does not run in each iteration (1, 10), before an exit, or after a
; call that may not return; an access of another part, by a call, of another type, by
; a copy; a volatile one; an address that changes.
; CHECK-LABEL: @keep
; CHECK:         store i32 1,
; CHECK-NEXT:    br label
; CHECK:         store i32 2,
; CHECK-NEXT:    br i1
; CHECK:         store i32 3,
; CHECK-NEXT:    call void @may_exit
; CHECK:         store i32 4,
; CHECK-NEXT:    getelementptr
; CHECK:         store i32 5,
; CHECK-NEXT:    call i1 @reads
; CHECK:         store i32 6,
; CHECK-NEXT:    load float
; CHECK:         store i32 7,
; CHECK-NEXT:    call void @llvm.memcpy
; CHECK:         store volatile i32 8,
; CHECK-NEXT:    br i1
; CHECK:         store i32 9,
; CHECK-NEXT:    getelementptr
; CHECK:         store i32 10,
; CHECK-NEXT:    br i1
define void @keep(ptr noalias align 4 dereferenceable(8) %0, ptr noalias %1, i1 %2) {
  br label %a
a:
  br i1 %2, label %a2, label %a3
a2:
  store i32 1, ptr %0, align 4
  br label %a3
a3:
  br i1 %2, label %a, label %b
b:
  br i1 %2, label %b2, label %c
b2:
  store i32 2, ptr %0, align 4
  br i1 %2, label %b, label %c
c:
  store i32 3, ptr %0, align 4
  call void @may_exit()
  br i1 %2, label %c, label %d
d:
  store i32 4, ptr %0, align 4
  %d1 = getelementptr i8, ptr %0, i64 2
  %d2 = load i1, ptr %d1, align 1
  br i1 %d2, label %d, label %e
e:
  store i32 5, ptr %0, align 4
  %e1 = call i1 @reads(ptr %0)
  br i1 %e1, label %e, label %f
f:
  store i32 6, ptr %0, align 4
  %f1 = load float, ptr %0, align 4
  %f2 = fcmp oeq float %f1, 0.0
  br i1 %f2, label %f, label %g
g:
  store i32 7, ptr %0, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr %1, ptr %0, i64 8, i1 false)
  br i1 %2, label %g, label %h
h:
  store volatile i32 8, ptr %0, align 4
  br i1 %2, label %h, label %i
i:
  %p = phi ptr [ %0, %h ], [ %p2, %i ]
  store i32 9, ptr %p, align 4
  %p2 = getelementptr i8, ptr %p, i64 4
  br i1 %2, label %i, label %j
j:
  br i1 %2, label %j2, label %j
j2:
  store i32 10, ptr %0, align 4
  br i1 %2, label %j, label %exit
exit:
  ret void
}

; Slots of this function: a volatile load, an element that may not exist, a way
; out that leads to a landing pad.
; CHECK-LABEL: @local_keep
; CHECK-NEXT:    [[X:%.*]] = alloca
; CHECK:         store i32 1, ptr [[X]]
; CHECK-NEXT:    load volatile
; CHECK:         store i32 2,
; CHECK-NEXT:    br label
; CHECK:         store i32 3,
; CHECK-NEXT:    invoke
define void @local_keep(i64 %0, i1 %1) personality ptr @personality {
  %x = alloca [4 x i32], align 4
  %y = getelementptr i32, ptr %x, i64 %0
  br label %a
a:
  store i32 1, ptr %x, align 4
  %a1 = load volatile i32, ptr %x, align 4
  %a2 = icmp eq i32 %a1, 0
  br i1 %a2, label %a, label %b
b:
  br i1 %1, label %b2, label %b3
b2:
  store i32 2, ptr %y, align 4
  br label %b3
b3:
  %b4 = icmp eq i64 %0, 0
  br i1 %b4, label %b, label %c
c:
  store i32 3, ptr %x, align 4
  invoke void @may_exit() to label %c2 unwind label %lpad
c2:
  br i1 %1, label %c, label %exit
exit:
  ret void
lpad:
  %l = landingpad { ptr, i32 } cleanup
  %l2 = call i1 @reads(ptr %x)
  br i1 %l2, label %exit, label %lpad2
lpad2:
  ret void
}
declare i32 @personality(...)

; If the pointers are equal, the float is what the memory has in the end.
; CHECK-LABEL: @last_type
; CHECK:         br i1
; CHECK:         store i32 {{.*}}, ptr %0, align 4, !tbaa
; CHECK-NEXT:    store float 1.0{{.*}}, ptr %1, align 4, !tbaa
; CHECK-NEXT:    ret void
define void @last_type(ptr %0, ptr %1, i1 %2) {
  br label %loop
loop:
  %i = load i32, ptr %0, align 4, !tbaa !1
  %i2 = add i32 %i, 1
  store i32 %i2, ptr %0, align 4, !tbaa !1
  store float 1.0, ptr %1, align 4, !tbaa !4
  br i1 %2, label %loop, label %exit
exit:
  ret void
}

; Without %1, the int is what the memory has in the end, if %0 is 0.
; CHECK-LABEL: @maybe_last_type
; CHECK:         store i32 7
; CHECK-NEXT:    br i1 %1
; CHECK:         store float 1.0
; CHECK-NEXT:    br label
; CHECK-NOT:     store
; CHECK:         ret i32
define i32 @maybe_last_type(i64 %0, i1 %1, i1 %2) {
  %a = alloca [4 x i32], align 16
  %p = getelementptr inbounds [4 x i32], ptr %a, i64 0, i64 %0
  store float 0.0, ptr %a, align 4, !tbaa !4
  br label %loop
loop:
  store i32 7, ptr %p, align 4, !tbaa !1
  br i1 %1, label %then, label %latch
then:
  store float 1.0, ptr %a, align 4, !tbaa !4
  br label %latch
latch:
  br i1 %2, label %loop, label %exit
exit:
  %r = load i32, ptr %p, align 4, !tbaa !1
  ret i32 %r
}

; %1 may point to the sum, so the stores stay, but the load goes.
; CHECK-LABEL: @load_only
; CHECK:         [[A:%.*]] = load i32, ptr %0, align 4
; CHECK-NEXT:    br label %[[LOOP:.*]]
; CHECK:       [[LOOP]]:
; CHECK-NEXT:    [[S:%.*]] = phi i32 [ [[A]], {{.*}} ], [ [[S2:%.*]], %[[LOOP]] ]
; CHECK-NEXT:    [[B:%.*]] = load i32, ptr %1
; CHECK-NEXT:    [[S2]] = add i32 [[S]], [[B]]
; CHECK-NEXT:    store i32 [[S2]], ptr %0, align 4
; CHECK-NEXT:    call i1 @reads
; CHECK-NEXT:    br i1
; CHECK-NOT:     store
; CHECK:         ret void
define void @load_only(ptr %0, ptr %1) {
  br label %loop
loop:
  %s = load i32, ptr %0, align 4
  %b = load i32, ptr %1, align 4
  %s2 = add i32 %s, %b
  store i32 %s2, ptr %0, align 4
  %c = call i1 @reads(ptr %0)
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; The store does not always run, but the load does, with its own alignment. In
; the second loop the load does not either, but it cannot fault.
; CHECK-LABEL: @load_only_if
; CHECK-NEXT:    load i32, ptr %0, align 1{{$}}
; CHECK:         phi i32
; CHECK-NEXT:    icmp
; CHECK-NEXT:    br i1
; CHECK:         store i32 1, ptr %0, align 4
; CHECK:         load i32, ptr %1, align 4
; CHECK-NEXT:    br label
; CHECK:         phi i32
; CHECK-NEXT:    br i1
; CHECK-NOT:     load i32
; CHECK:         store i32 {{.*}}, ptr %1, align 4
; CHECK-NOT:     load i32
; CHECK:         ret void
define void @load_only_if(ptr %0, ptr noalias align 4 dereferenceable(4) %1, i1 %2) {
  br label %a
a:
  %a1 = load i32, ptr %0, align 1
  %a2 = icmp eq i32 %a1, 0
  br i1 %a2, label %a3, label %a4
a3:
  store i32 1, ptr %0, align 4
  br label %a4
a4:
  br i1 %2, label %a, label %pre
pre:
  br label %b
b:
  br i1 %2, label %b2, label %b4
b2:
  %b3 = load i32, ptr %1, align 4
  %c = add i32 %b3, 1
  store i32 %c, ptr %1, align 4
  br label %b4
b4:
  %d = call i1 @reads(ptr %1)
  br i1 %d, label %b, label %exit
exit:
  ret void
}

; The call may free the object, so the load may fault.
; CHECK-LABEL: @load_after_free
; CHECK-NEXT:    call void @may_free()
; CHECK-NEXT:    br label
; CHECK:         br i1
; CHECK:         load i32, ptr %0
define void @load_after_free(ptr noalias align 4 dereferenceable(4) %0, i1 %1) {
  call void @may_free()
  br label %b
b:
  br i1 %1, label %b2, label %b4
b2:
  %b3 = load i32, ptr %0, align 4
  %c = add i32 %b3, 1
  store i32 %c, ptr %0, align 4
  br label %b4
b4:
  %d = call i1 @reads(ptr %0)
  br i1 %d, label %b, label %exit
exit:
  ret void
}

; Another store may change the memory; the load may fault, or not be reached; a
; call writes.
; CHECK-LABEL: @load_keep
; CHECK:         br label %[[LOOP:.*]]
; CHECK:       [[LOOP]]:
; CHECK-NEXT:    load i32, ptr %0
; CHECK:         store i32 {{.*}}, ptr %0
; CHECK-NEXT:    store i32 1, ptr %1
; CHECK:         br i1
; CHECK:         load i32, ptr %0
; CHECK:         call void @may_exit()
; CHECK-NEXT:    load i32, ptr %1
; CHECK:         call i1 @reads
; CHECK:         load i32, ptr %1
; CHECK-NEXT:    add
; CHECK-NEXT:    store
; CHECK-NEXT:    call i1 @writes
define void @load_keep(ptr %0, ptr %1, i1 %2) {
  br label %a
a:
  %a1 = load i32, ptr %0, align 4
  %a2 = add i32 %a1, 1
  store i32 %a2, ptr %0, align 4
  store i32 1, ptr %1, align 4
  br i1 %2, label %a, label %b
b:
  br i1 %2, label %b2, label %b4
b2:
  %b3 = load i32, ptr %0, align 4
  %c = add i32 %b3, 1
  store i32 %c, ptr %0, align 4
  br label %b4
b4:
  %d = call i1 @reads(ptr %0)
  br i1 %d, label %b, label %e
e:
  call void @may_exit()
  %e1 = load i32, ptr %1, align 4
  %e2 = add i32 %e1, 1
  store i32 %e2, ptr %1, align 4
  %e3 = call i1 @reads(ptr %1)
  br i1 %e3, label %e, label %pre
pre:
  br label %f
f:
  %f1 = load i32, ptr %1, align 4
  %f2 = add i32 %f1, 1
  store i32 %f2, ptr %1, align 4
  %f3 = call i1 @writes(ptr %1)
  br i1 %f3, label %f, label %exit
exit:
  ret void
}

; No way out: the stores would be lost.
; CHECK-LABEL: @forever
; CHECK:         br label %[[LOOP:.*]]
; CHECK:       [[LOOP]]:
; CHECK-NEXT:    store i32
; CHECK-NEXT:    br label %[[LOOP]]
define void @forever(ptr %0) {
  br label %loop
loop:
  store i32 1, ptr %0, align 4
  br label %loop
}

!1 = !{!2, !2, i64 0}
!2 = !{!"int", !3}
!3 = !{!"char", !6}
!4 = !{!5, !5, i64 0}
!5 = !{!"float", !3}
!6 = !{!"tbaa"}
