; RUN: llvm-as %s -o %t.bc && miniopt -verify -passes=licm -S %t.bc -o - | FileCheck %s
; RUN: miniopt -passes=licm %t.bc -o - | llvm-dis | FileCheck %s

@g = global [2 x i32] zeroinitializer, align 4

declare void @clobber()
declare void @no_free() nofree
declare void @quiet() nounwind willreturn memory(none)
declare void @leave() memory(none)
declare i32 @llvm.abs.i32(i32, i1)
declare i32 @pure(i32) nounwind willreturn memory(none)

; To the preheader of the outermost loop where the operands do not change; a
; header with two ways in gets a preheader and a phi.
; CHECK-LABEL: @nest
; CHECK:       [[I:%.*]] = phi i32 [ [[P:%.*]], %[[PRE:.*]] ], [
; CHECK-NEXT:  mul i32 [[I]], 3
; CHECK-NEXT:  br label
; CHECK:       phi i32
; CHECK-NEXT:  xor i32
; CHECK-NEXT:  icmp
; CHECK:       [[PRE]]:
; CHECK-NEXT:  [[P]] = phi i32 [ 1, {{.*}} ], [ 2, {{.*}} ]
; CHECK-NEXT:  [[X:%.*]] = mul i32 %1, %1
; CHECK-NEXT:  add i32 [[X]], 1
; CHECK-NEXT:  br label
define i32 @nest(i1 %0, i32 %1) {
  br i1 %0, label %a, label %b
a:
  br label %outer
b:
  call void @clobber()
  br label %outer
outer:
  %i = phi i32 [ 1, %a ], [ 2, %b ], [ %i2, %latch ]
  br label %inner
inner:
  %j = phi i32 [ 0, %outer ], [ %j2, %inner ]
  %x = mul i32 %1, %1
  %y = add i32 %x, 1
  %z = mul i32 %i, 3
  %j2 = xor i32 %j, %z
  %c = icmp slt i32 %j2, %y
  br i1 %c, label %inner, label %latch
latch:
  %i2 = add i32 %i, %j2
  %d = icmp slt i32 %i2, 100
  br i1 %d, label %outer, label %e
e:
  ret i32 %i2
}

; Memory: %0 is not written, %1 is.
; CHECK-LABEL: @loads
; CHECK:       load i32, ptr %0
; CHECK-NEXT:  br label
; CHECK:       phi
; CHECK-NEXT:  load i32, ptr %1
define void @loads(ptr noalias %0, ptr noalias %1, i32 %2) {
  br label %l
l:
  %i = phi i32 [ 0, %3 ], [ %j, %l ]
  %a = load i32, ptr %0
  %b = load i32, ptr %1
  %s = add i32 %a, %b
  store i32 %s, ptr %1
  %j = add i32 %i, 1
  %c = icmp slt i32 %j, %2
  br i1 %c, label %l, label %e
e:
  ret void
}

; What may trap moves only if the loop always gets there: not after a call that
; may not come back, not on one side of a branch, not past an exit.
; CHECK-LABEL: @trap
; CHECK:       load i32, ptr %0
; CHECK-NEXT:  sdiv i32 %1, %2
; CHECK-NEXT:  br label
; CHECK:       br i1 %3
; CHECK:       load i32, ptr %5
; CHECK:       call void @leave()
; CHECK-NEXT:  udiv i32 %1, %2
define i32 @trap(ptr %0, i32 %1, i32 %2, i1 %3, i1 %4, ptr %5) {
  br label %h
h:
  call void @quiet()
  %a = load i32, ptr %0
  br i1 %3, label %t, label %m
t:
  %b = load i32, ptr %5
  br label %m
m:
  %p = phi i32 [ 0, %h ], [ %b, %t ]
  %d = sdiv i32 %1, %2
  call void @leave()
  %u = udiv i32 %1, %2
  %x = add i32 %a, %p
  %y = add i32 %x, %d
  %z = add i32 %y, %u
  br i1 %4, label %h, label %e
e:
  ret i32 %z
}

; CHECK-LABEL: @after_exit
; CHECK:       br i1 %2
; CHECK:       load i32, ptr %0
define i32 @after_exit(ptr %0, i1 %1, i1 %2) {
  br label %h
h:
  br i1 %2, label %m, label %e
m:
  %a = load i32, ptr %0
  call void @use(i32 %a)
  br i1 %1, label %h, label %e
e:
  ret i32 0
}
declare void @use(i32) nounwind willreturn memory(none)

; The call is in another block on the way to the load.
; CHECK-LABEL: @stop_before
; CHECK:       call void @leave()
; CHECK:       load i32, ptr %0
define i32 @stop_before(ptr %0, i1 %1, i1 %2) {
  br label %h
h:
  call void @leave()
  br i1 %1, label %t, label %m
t:
  call void @leave()
  br label %m
m:
  %a = load i32, ptr %0
  br i1 %2, label %h, label %e
e:
  ret i32 %a
}

; The way back to the header does not lead to the load.
; CHECK-LABEL: @continue
; CHECK:       br i1 %1
; CHECK:       load i32, ptr %0
define i32 @continue(ptr %0, i1 %1) {
  br label %h
h:
  br i1 %1, label %h, label %m
m:
  %a = load i32, ptr %0
  %c = icmp eq i32 %a, 0
  br i1 %c, label %h, label %e
e:
  ret i32 %a
}

; Loads that cannot fault move anyway, without the facts about the place where
; they were. The others are past the end, not aligned, or of unknown memory.
; CHECK-LABEL: @dereferenceable
; CHECK-NEXT:  load i32, ptr %0, align 4{{$}}
; CHECK-NEXT:  load i32, ptr getelementptr {{.*}}@g{{.*}}, align 4{{$}}
; CHECK-NEXT:  getelementptr
; CHECK-NEXT:  call i32 @llvm.abs.i32(i32 %4, i1 true)
; CHECK-NEXT:  add
; CHECK-NEXT:  br label
; CHECK:       br i1
; CHECK:       load i32, ptr {{.*}}, align 4, !tbaa
; CHECK-NEXT:  load i32, ptr %0, align 8
; CHECK-NEXT:  load i32, ptr %1, align 4
; CHECK-NEXT:  call i32 @pure
define i32 @dereferenceable(ptr align 4 dereferenceable(4) %0, ptr %1, i1 %2, i1 %3, i32 %4) {
  br label %h
h:
  br i1 %2, label %t, label %m
t:
  %a = load i32, ptr %0, align 4, !tbaa !0, !noundef !4
  %b = load i32, ptr getelementptr (i8, ptr @g, i64 4), align 4, !tbaa !0
  %q = getelementptr i8, ptr %0, i64 4
  %c = load i32, ptr %q, align 4, !tbaa !0
  %d = load i32, ptr %0, align 8
  %f = load i32, ptr %1, align 4
  %g = call i32 @llvm.abs.i32(i32 %4, i1 true)
  %i = call i32 @pure(i32 %4)
  %r = add i32 %a, %b
  %s = add i32 %r, %c
  %u = add i32 %s, %d
  %v = add i32 %u, %f
  %w = add i32 %v, %g
  %x = add i32 %w, %i
  br label %m
m:
  %p = phi i32 [ 0, %h ], [ %x, %t ]
  br i1 %3, label %h, label %e
e:
  ret i32 %p
}

; A call may free an object of the caller: a load that may not run stays in the
; loop if one comes before, also in the last iteration of a loop around it.
; CHECK-LABEL: @freed
; CHECK:       [[O:.*]]:
; CHECK:         load i32, ptr %1
; CHECK-NEXT:    br label
; CHECK:         br i1 %2
; CHECK:         load i32, ptr %0
; CHECK-NEXT:    call void @use
; CHECK:         call void @clobber()
define void @freed(ptr align 4 dereferenceable(4) %0, ptr byval(i32) align 4 %1, i1 %2, i1 %3) {
  br label %o
o:
  br label %h
h:
  br i1 %2, label %t, label %m
t:
  %a = load i32, ptr %0, align 4
  call void @use(i32 %a)
  %b = load i32, ptr %1, align 4
  call void @use(i32 %b)
  br label %m
m:
  br i1 %3, label %h, label %l
l:
  call void @clobber()
  br i1 %3, label %o, label %e
e:
  ret void
}

; It comes later, or does not free.
; CHECK-LABEL: @not_freed
; CHECK-NEXT:    call void @no_free()
; CHECK-NEXT:    load i32, ptr %0
; CHECK-NEXT:    br label
define void @not_freed(ptr align 4 dereferenceable(4) %0, i1 %1, i1 %2) {
  call void @no_free()
  br label %h
h:
  br i1 %1, label %t, label %m
t:
  %a = load i32, ptr %0, align 4
  call void @use(i32 %a)
  br label %m
m:
  br i1 %2, label %h, label %e
e:
  call void @clobber()
  ret void
}

!0 = !{!1, !1, i64 0}
!1 = !{!"int", !2, i64 0}
!2 = !{!"char", !3, i64 0}
!3 = !{!"root"}
!4 = !{}

; An atomic load stays, and so does a load after it. What may trap can pass it
; unless it is volatile.
; CHECK-LABEL: @atomic
; CHECK-NEXT:  udiv i32 1, %2
; CHECK-NEXT:  br label
; CHECK:       load atomic i32, ptr @seven
; CHECK-NEXT:  load atomic i32, ptr %0
; CHECK-NEXT:  load i32, ptr %1
; CHECK-NEXT:  load atomic volatile i32, ptr %0
; CHECK-NEXT:  udiv i32 2, %2
@seven = constant i32 7
define i32 @atomic(ptr %0, ptr %1, i32 %2) {
  br label %a
a:
  %s = load atomic i32, ptr @seven acquire, align 4
  %l = load atomic i32, ptr %0 acquire, align 4
  %x = udiv i32 1, %2
  %m = load i32, ptr %1
  %v = load atomic volatile i32, ptr %0 acquire, align 4
  %y = udiv i32 2, %2
  %z = xor i32 %x, %y
  %c = icmp eq i32 %l, %z
  br i1 %c, label %a, label %b
b:
  ret i32 %m
}
