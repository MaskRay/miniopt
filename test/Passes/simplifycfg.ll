; RUN: miniopt -verify -passes=simplifycfg -S %s -o - | FileCheck %s

declare void @use(i32)
declare i32 @__gxx_personality_v0(...)

; Constant and duplicate branches; the merged block keeps the phi's value.
; CHECK-LABEL: @constant
; CHECK-NEXT:  call void @use(i32 3)
; CHECK-NEXT:  call void @use(i32 7)
; CHECK-NEXT:  ret void
define void @constant(i1 %0) {
  br i1 true, label %a, label %b
a:
  switch i32 2, label %b [ i32 1, label %a2
                           i32 2, label %c ]
a2:
  call void @use(i32 1)
  br label %c
b:
  call void @use(i32 2)
  br label %c
c:
  %p = phi i32 [ 1, %a2 ], [ 2, %b ], [ 3, %a ]
  call void @use(i32 %p)
  br i1 %0, label %d, label %d
d:
  call void @use(i32 7)
  ret void
}

; CHECK-LABEL: @select
; CHECK-NEXT:  %3 = add nsw i32 %1, 1
; CHECK-NEXT:  %4 = select i1 %0, i32 %3, i32 %1
; CHECK-NEXT:  ret i32 %4
define i32 @select(i1 %0, i32 %1) {
  br i1 %0, label %a, label %b
a:
  %x = add nsw i32 %1, 1
  br label %b
b:
  %p = phi i32 [ %x, %a ], [ %1, %2 ]
  %q = phi i32 [ %1, %a ], [ %1, %2 ]
  ret i32 %p
}

; A division may trap, a load may fault.
; CHECK-LABEL: @no_speculation
; CHECK:       br i1
; CHECK:       udiv i32 %1, %1
; CHECK:       br i1
; CHECK:       load i32
define i32 @no_speculation(i1 %0, i32 %1, ptr %2) {
  br i1 %0, label %a, label %b
a:
  %x = udiv i32 %1, %1
  br label %b
b:
  %p = phi i32 [ %x, %a ], [ 0, %3 ]
  br i1 %0, label %c, label %d
c:
  %y = load i32, ptr %2
  br label %d
d:
  %q = phi i32 [ %y, %c ], [ %p, %b ]
  ret i32 %q
}

; Empty blocks disappear, except where a predecessor would get two values.
; CHECK-LABEL: @forward
; CHECK:       switch i32 %0, label %[[C:.*]] [
; CHECK-NEXT:    i32 1, label %[[A:.*]]
; CHECK-NEXT:    i32 2, label %[[B:.*]]
; CHECK-NEXT:  ]
; CHECK:       phi i32 [ 4, %1 ], [ 5, %[[A]] ], [ 6, %[[B]] ]
define i32 @forward(i32 %0) {
  switch i32 %0, label %c [ i32 1, label %a
                            i32 2, label %b
                            i32 3, label %dead ]
a:
  br label %c
b:
  call void @use(i32 1)
  br label %b2
b2:
  br label %c
c:
  %p = phi i32 [ 4, %1 ], [ 5, %a ], [ 6, %b2 ]
  ret i32 %p
dead:
  unreachable
}

; The loop header cannot take over the phi of its preheader, which the loop
; uses.
; CHECK-LABEL: @preheader
; CHECK:       [[P:%.*]] = phi i32 [ 1, {{.*}} ], [ 2, {{.*}} ]
; CHECK:       phi i32 [ [[P]], {{.*}} ]
; CHECK-NEXT:  add i32 {{.*}}, [[P]]
define i32 @preheader(i1 %0) {
  br i1 %0, label %a, label %b
a:
  call void @use(i32 1)
  br label %h
b:
  call void @use(i32 2)
  br label %h
h:
  %p = phi i32 [ 1, %a ], [ 2, %b ]
  br label %l
l:
  %i = phi i32 [ %p, %h ], [ %j, %l ]
  %j = add i32 %i, %p
  %c = icmp slt i32 %j, 100
  br i1 %c, label %l, label %e
e:
  ret i32 %j
}

; %a has another predecessor.
; CHECK-LABEL: @shared
; CHECK-NOT:   select
; CHECK:       ret i32 9
define i32 @shared(i1 %0, i1 %1, i32 %2) {
  br i1 %0, label %x, label %y
x:
  br i1 %1, label %a, label %m
y:
  call void @use(i32 1)
  br i1 %1, label %a, label %z
a:
  %v = add i32 %2, 1
  br label %m
m:
  %p = phi i32 [ %v, %a ], [ 0, %x ]
  ret i32 %p
z:
  ret i32 9
}

; CHECK-LABEL: @unreachable_side
; CHECK-NEXT:  call void @use(i32 1)
; CHECK-NEXT:  ret void
define void @unreachable_side(i1 %0) {
  br i1 %0, label %dead, label %live
dead:
  unreachable
live:
  call void @use(i32 1)
  ret void
}

; The weights do not fit the remaining cases.
; CHECK-LABEL: @weights
; CHECK:       i32 2, label
; CHECK-NEXT:  i32 3, label
; CHECK-NEXT:  ]{{$}}
define void @weights(i32 %0) {
  switch i32 %0, label %a [ i32 1, label %dead
                            i32 2, label %b
                            i32 3, label %b ], !prof !0
dead:
  unreachable
a:
  call void @use(i32 1)
  ret void
b:
  call void @use(i32 2)
  ret void
}

; CHECK-LABEL: @one_case
; CHECK-NEXT:  [[C:%.*]] = icmp eq i32 %0, 5
; CHECK-NEXT:  br i1 [[C]], label %[[A:.*]], label
; CHECK:       [[A]]:
; CHECK-NEXT:  call void @use(i32 1)
define void @one_case(i32 %0) {
  switch i32 %0, label %b [ i32 5, label %a ]
a:
  call void @use(i32 1)
  ret void
b:
  call void @use(i32 2)
  ret void
}

; %a loses the edge of the case that no i1 takes.
; CHECK-LABEL: @switch_on_bool
; CHECK-NEXT:  br i1 %0, label %[[B:.*]], label %[[A:.*]]
; CHECK:       [[A]]:
; CHECK-NEXT:  phi i32 [ 3, %{{.*}} ], [ 4, %[[B]] ]
; CHECK:       [[B]]:
; CHECK-NEXT:  call void @use(i32 2)
define i32 @switch_on_bool(i1 %0) {
  %x = zext i1 %0 to i32
  switch i32 %x, label %c [ i32 0, label %a
                            i32 1, label %b
                            i32 2, label %a ]
a:
  %p = phi i32 [ 3, %1 ], [ 3, %1 ], [ 4, %b ]
  call void @use(i32 1)
  ret i32 %p
b:
  call void @use(i32 2)
  br label %a
c:
  call void @use(i32 3)
  ret i32 0
}

; Neither value has a case.
; CHECK-LABEL: @default_of_bool
; CHECK-NEXT:  ret i32 1
define i32 @default_of_bool(i1 %0) {
  %x = zext i1 %0 to i32
  switch i32 %x, label %b [ i32 2, label %a
                            i32 3, label %a ]
a:
  ret i32 0
b:
  ret i32 1
}

; CHECK-LABEL: @switch_on_two_bits
; CHECK:       switch i32
define i32 @switch_on_two_bits(i2 %0) {
  %x = zext i2 %0 to i32
  switch i32 %x, label %b [ i32 0, label %a
                            i32 2, label %a ]
a:
  ret i32 0
b:
  ret i32 1
}

; Without the zeros below them, the cases fit a jump table.
; CHECK-LABEL: @shifted_cases
; CHECK-NEXT:  [[A:%.*]] = and i64 %0, 4160749568
; CHECK-NEXT:  [[S:%.*]] = lshr i64 [[A]], 27
; CHECK-NEXT:  switch i64 [[S]], label %{{.*}} [
; CHECK-NEXT:    i64 1, label
; CHECK-NEXT:    i64 2, label
; CHECK-NEXT:    i64 3, label
; CHECK-NEXT:    i64 31, label
; CHECK-NEXT:  ]
define i32 @shifted_cases(i64 %0) {
  %x = and i64 %0, 4160749568
  switch i64 %x, label %e [ i64 134217728, label %a
                            i64 268435456, label %b
                            i64 402653184, label %c
                            i64 4160749568, label %d ]
a:
  ret i32 1
b:
  ret i32 2
c:
  ret i32 3
d:
  ret i32 4
e:
  ret i32 5
}

; Too few cases, too far from each other, and a case with a bit that the mask
; clears.
; CHECK-LABEL: @not_shifted
; CHECK-NOT:   lshr
; CHECK:       ret i32 5
define i32 @not_shifted(i64 %0) {
  %x = and i64 %0, 240
  %y = and i64 %0, 65520
  switch i64 %x, label %s2 [ i64 16, label %a
                            i64 32, label %b
                            i64 48, label %c ]
s2:
  switch i64 %y, label %s3 [ i64 16, label %a
                            i64 32, label %b
                            i64 48, label %c
                            i64 65520, label %d ]
s3:
  switch i64 %x, label %e [ i64 16, label %a
                            i64 32, label %b
                            i64 48, label %c
                            i64 65, label %d ]
a:
  ret i32 1
b:
  ret i32 2
c:
  ret i32 3
d:
  ret i32 4
e:
  ret i32 5
}

; %p and %q know where %m goes. %t reads a phi of %m, which has two values there
; now; %f merges what it got from %m with what comes from %q.
; CHECK-LABEL: @decided
; CHECK-NEXT:    switch i32 %0, label %[[X:.*]] [
; CHECK-NEXT:      i32 1, label %[[P:.*]]
; CHECK-NEXT:      i32 2, label %[[Q:.*]]
; CHECK:       [[P]]:
; CHECK-NEXT:    call void @use(i32 1)
; CHECK-NEXT:    br label %[[T:.*]]
; CHECK:       [[Q]]:
; CHECK-NEXT:    call void @use(i32 2)
; CHECK-NEXT:    br label %[[F:.*]]
; CHECK:       [[X]]:
; CHECK-NEXT:    call void @use(i32 3)
; CHECK-NEXT:    br i1 %1, label %[[T]], label %[[F]]
; CHECK:       [[T]]:
; CHECK-NEXT:    [[V:%.*]] = phi i32 [ 30, %[[X]] ], [ 10, %[[P]] ]
; CHECK-NEXT:    call void @use(i32 [[V]])
; CHECK-NEXT:    br label %[[F]]
; CHECK:       [[F]]:
; CHECK-NEXT:    [[W:%.*]] = phi i32 [ 30, %[[X]] ], [ [[V]], %[[T]] ], [ 20, %[[Q]] ]
; CHECK-NEXT:    ret i32 [[W]]
define i32 @decided(i32 %0, i1 %1) {
  switch i32 %0, label %x [ i32 1, label %p
                            i32 2, label %q ]
p:
  call void @use(i32 1)
  br label %m
q:
  call void @use(i32 2)
  br label %m
x:
  call void @use(i32 3)
  br label %m
m:
  %c = phi i1 [ true, %p ], [ false, %q ], [ %1, %x ]
  %v = phi i32 [ 10, %p ], [ 20, %q ], [ 30, %x ]
  br i1 %c, label %t, label %f
t:
  call void @use(i32 %v)
  br label %f
f:
  %w = phi i32 [ %v, %m ], [ %v, %t ]
  ret i32 %w
}

; %p and %q only jump to %m, and get its branch. %x and %y have one already.
; CHECK-LABEL: @copied
; CHECK:         [[P:%.*]] = icmp slt i32 %1, %2
; CHECK-NEXT:    br i1 [[P]], label %[[T:.*]], label %[[F:.*]], !prof ![[W:[0-9]+]]
; CHECK:         call void @use(i32 2)
; CHECK-NEXT:    br i1 %3, label %[[T]], label %[[F]], !prof ![[W]]
; CHECK:         [[C:%.*]] = phi i1 [ %4, %{{.*}} ], [ %3, %{{.*}} ]{{$}}
; CHECK-NEXT:    [[V:%.*]] = phi i32
; CHECK-NEXT:    br i1 [[C]], label %[[T]], label %[[F]], !prof ![[W]]
; CHECK:       [[T]]:
; CHECK-NEXT:    [[W:%.*]] = phi i32 [ [[V]], %{{.*}} ], [ {{[12]}}0, %{{.*}} ], [ {{[12]}}0, %{{.*}} ]
; CHECK-NEXT:    call void @use(i32 [[W]])
define void @copied(i32 %0, i32 %1, i32 %2, i1 %3, i1 %4) {
  switch i32 %0, label %x [ i32 1, label %p
                            i32 2, label %q
                            i32 3, label %y ]
p:
  %c1 = icmp slt i32 %1, %2
  br label %m
q:
  call void @use(i32 2)
  br label %m
x:
  call void @use(i32 3)
  br i1 %3, label %m, label %f
y:
  call void @use(i32 4)
  br i1 %4, label %m, label %f
m:
  %c = phi i1 [ %c1, %p ], [ %3, %q ], [ %4, %x ], [ %3, %y ]
  %v = phi i32 [ 10, %p ], [ 20, %q ], [ 30, %x ], [ 40, %y ]
  br i1 %c, label %t, label %f, !prof !11
t:
  call void @use(i32 %v)
  ret void
f:
  call void @use(i32 0)
  ret void
}

; %u, further down, reads a phi of %m.
; CHECK-LABEL: @read_later
; CHECK:         phi i1 [ true, {{.*}} ], [ %1, {{.*}} ]
define i32 @read_later(i1 %0, i1 %1) {
  br i1 %0, label %p, label %x
p:
  call void @use(i32 1)
  br label %m
x:
  call void @use(i32 3)
  br label %m
m:
  %c = phi i1 [ true, %p ], [ %1, %x ]
  %v = phi i32 [ 10, %p ], [ 30, %x ]
  br i1 %c, label %t, label %f
t:
  call void @use(i32 0)
  br i1 %1, label %u, label %f
f:
  ret i32 0
u:
  call void @use(i32 %v)
  br label %f
}

; The loop keeps one entry.
; CHECK-LABEL: @header
; CHECK:         phi i1 [ false, {{.*}} ], [ {{%.*}}, {{.*}} ]
define void @header() {
entry:
  call void @use(i32 1)
  br label %h
h:
  %c = phi i1 [ false, %entry ], [ %d, %b ]
  br i1 %c, label %e, label %b
b:
  %d = call i1 @cond()
  br label %h
e:
  ret void
}

; %p reaches %t twice, with different values.
; CHECK-LABEL: @twice
; CHECK:         select i1 %2, i32 6, i32 5
define i32 @twice(i1 %0, i1 %1, i1 %2) {
  br i1 %0, label %p, label %x
p:
  call void @use(i32 1)
  br i1 %2, label %m, label %t
x:
  call void @use(i32 3)
  br label %m
m:
  %c = phi i1 [ true, %p ], [ %1, %x ]
  br i1 %c, label %t, label %f
t:
  %w = phi i32 [ 5, %p ], [ 6, %m ]
  ret i32 %w
f:
  call void @use(i32 4)
  ret i32 0
}
declare i1 @cond()

; The memory was just written: the first store can go.
; CHECK-LABEL: @store(
; CHECK-NEXT:  %4 = add i32 %1, 1
; CHECK-NEXT:  [[S:%.*]] = select i1 %0, i32 %4, i32 0
; CHECK-NEXT:  store i32 [[S]], ptr %2, align 4
; CHECK-NEXT:  [[R:%.*]] = select i1 %0, i32 %4, i32 0
; CHECK-NEXT:  ret i32 [[R]]
define i32 @store(i1 %0, i32 %1, ptr %2) {
  store i32 0, ptr %2, align 4
  br i1 %0, label %then, label %end
then:
  %x = add i32 %1, 1
  store i32 %x, ptr %2, align 4
  br label %end
end:
  %r = phi i32 [ %x, %then ], [ 0, %3 ]
  ret i32 %r
}

; The first store is in a block before, which goes to another one, too.
; CHECK-LABEL: @clamp
; CHECK-NEXT:  store float %0, ptr %1, align 4
; CHECK-NEXT:  [[L:%.*]] = fcmp olt float %0, 0.000000e+00
; CHECK-NEXT:  [[H:%.*]] = fcmp ogt float %0, 1.000000e+00
; CHECK-NEXT:  [[A:%.*]] = select i1 [[H]], float 1.000000e+00, float %0
; CHECK-NEXT:  [[B:%.*]] = select i1 [[L]], float 0.000000e+00, float [[A]]
; CHECK-NEXT:  store float [[B]], ptr %1, align 4
; CHECK-NEXT:  ret void
define void @clamp(float %0, ptr %1) {
  store float %0, ptr %1, align 4
  %a = fcmp olt float %0, 0.0
  br i1 %a, label %low, label %other
low:
  store float 0.0, ptr %1, align 4
  br label %end
other:
  %b = fcmp ogt float %0, 1.0
  br i1 %b, label %high, label %end
high:
  store float 1.0, ptr %1, align 4
  br label %end
end:
  ret void
}

; The load may read what the first store wrote; the metadata differs.
; CHECK-LABEL: @store_on_false(
; CHECK-NEXT:  store i32 0, ptr %2, align 4, !tbaa
; CHECK-NEXT:  load i32, ptr %1
; CHECK-NEXT:  [[S:%.*]] = select i1 %0, i32 0, i32 7
; CHECK-NEXT:  store i32 [[S]], ptr %2, align 4{{$}}
; CHECK-NEXT:  ret i32
define i32 @store_on_false(i1 %0, ptr %1, ptr %2) {
  store i32 0, ptr %2, align 4, !tbaa !2
  %r = load i32, ptr %1
  br i1 %0, label %end, label %else
else:
  store i32 7, ptr %2, align 4, !tbaa !3, !noalias !6
  br label %end
end:
  ret i32 %r
}

; Another place, a call that writes, a volatile store, less alignment, an invoke that writes.
; CHECK-LABEL: @no_store(
; CHECK-COUNT-5: br i1 %0
; CHECK-NOT:   select
; CHECK:       ret void
define void @no_store(i1 %0, ptr %1, ptr %2) personality ptr @__gxx_personality_v0 {
  store i32 0, ptr %1, align 4
  br i1 %0, label %then1, label %end1
then1:
  store i32 1, ptr %2, align 4
  br label %end1
end1:
  store i32 0, ptr %2, align 4
  call void @use(i32 0)
  br i1 %0, label %then2, label %end2
then2:
  store i32 1, ptr %2, align 4
  br label %end2
end2:
  store i32 0, ptr %2, align 4
  br i1 %0, label %then3, label %end3
then3:
  store volatile i32 1, ptr %2, align 4
  br label %end3
end3:
  store i32 0, ptr %2, align 2
  br i1 %0, label %then4, label %end4
then4:
  store i32 1, ptr %2, align 4
  br label %end4
end4:
  store i32 0, ptr %2, align 4
  invoke void @use(i32 0) to label %next unwind label %unwind
next:
  br i1 %0, label %then5, label %end5
then5:
  store i32 1, ptr %2, align 4
  br label %end5
end5:
  ret void
unwind:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
}

; The loop at %b loses its only predecessor, itself, when its branch is folded.
; CHECK-LABEL: @unreachable_loop
; CHECK-NEXT:  ret void
define void @unreachable_loop() {
  br label %a
a:
  br i1 true, label %exit, label %b
b:
  br i1 true, label %a, label %b
exit:
  ret void
}

; The branch back keeps what the block before said about the loop.
; CHECK-LABEL: @loop_metadata
; CHECK:       br i1 %0, label %{{.*}}, label %{{.*}}, !llvm.loop
define void @loop_metadata(i1 %0) {
  br label %a
a:
  call void @use(i32 1)
  br label %b, !llvm.loop !9
b:
  br i1 %0, label %a, label %exit
exit:
  ret void
}

!0 = !{!"branch_weights", i32 1, i32 2, i32 3, i32 4}
!1 = !{!"root"}
!2 = !{!4, !4, i64 0}
!3 = !{!5, !5, i64 0}
!4 = !{!"int", !1, i64 0}
!5 = !{!"enum", !1, i64 0}
!6 = !{!7}
!7 = distinct !{!7, !8}
!8 = distinct !{!8}
!9 = distinct !{!9, !10}
!10 = !{!"llvm.loop.mustprogress"}

; Stores to one place on all ways to a block become one there, with what they
; have in common.
; CHECK-LABEL: @sink
; CHECK-NEXT:  [[X:%.*]] = add i32 %1, 1
; CHECK-NEXT:  [[S:%.*]] = select i1 %0, i32 [[X]], i32 2
; CHECK-NEXT:  [[P:%.*]] = getelementptr i8, ptr %2, i64 8
; CHECK-NEXT:  store i32 [[S]], ptr [[P]], align 2{{$}}
; CHECK-NEXT:  ret void
define void @sink(i1 %0, i32 %1, ptr %2) {
  br i1 %0, label %then, label %else
then:
  %x = add i32 %1, 1
  %p = getelementptr i8, ptr %2, i64 8
  store i32 %x, ptr %p, align 4, !tbaa !2, !noalias !6
  br label %end
else:
  %q = getelementptr i8, ptr %2, i64 8
  store i32 2, ptr %q, align 2, !tbaa !3
  br label %end
end:
  ret void
}

declare void @writes() nounwind

; Another place, a volatile store, another type, a way without a store, a loop.
; CHECK-LABEL: @no_sink
; CHECK-COUNT-5: br i1 %0
; CHECK-NOT:   select
; CHECK:       ret void
define void @no_sink(i1 %0, ptr %1, ptr %2) {
  br i1 %0, label %then1, label %else1
then1:
  store i32 1, ptr %1, align 4
  br label %end1
else1:
  store i32 1, ptr %2, align 4
  br label %end1
end1:
  br i1 %0, label %then2, label %else2
then2:
  store volatile i32 1, ptr %1, align 4
  br label %end2
else2:
  store i32 1, ptr %1, align 4
  br label %end2
end2:
  br i1 %0, label %then3, label %else3
then3:
  store i32 1, ptr %1, align 4
  br label %end3
else3:
  store float 1.0, ptr %1, align 4
  br label %end3
end3:
  br i1 %0, label %then4, label %end4
then4:
  store i32 1, ptr %1, align 4
  br label %end4
end4:
  store i32 1, ptr %1, align 4
  br label %loop
loop:
  %c = call i1 @cond()
  br i1 %c, label %latch, label %exit
latch:
  store i32 1, ptr %1, align 4
  br label %loop
exit:
  br i1 %0, label %a, label %b
a:
  call void @writes()
  br label %b
b:
  ret void
}

; Three values stay in their blocks, one value moves to the join.
; CHECK-LABEL: @store_in_cases
; CHECK-COUNT-3: store i16 {{[123]}}, ptr %1
; CHECK-NOT:     store
; CHECK-LABEL: @same_store_in_cases
; CHECK-COUNT-1: store i16 1, ptr %1
; CHECK-NOT:     store
; CHECK:         ret i32
define i32 @store_in_cases(i32 %0, ptr %1) {
  switch i32 %0, label %d [
    i32 0, label %a
    i32 1, label %b
  ]
a:
  store i16 1, ptr %1
  br label %e
b:
  store i16 2, ptr %1
  br label %e
d:
  store i16 3, ptr %1
  br label %e
e:
  %r = phi i32 [ 4, %a ], [ 5, %b ], [ 9, %d ]
  ret i32 %r
}
define i32 @same_store_in_cases(i32 %0, ptr %1) {
  switch i32 %0, label %d [
    i32 0, label %a
    i32 1, label %b
  ]
a:
  store i16 1, ptr %1
  br label %e
b:
  store i16 1, ptr %1
  br label %e
d:
  store i16 1, ptr %1
  br label %e
e:
  %r = phi i32 [ 4, %a ], [ 5, %b ], [ 9, %d ]
  ret i32 %r
}
!11 = !{!"branch_weights", i32 1, i32 9}

; A branch that goes one way in more than 99 % of the cases does not become a select.
; CHECK-LABEL: @predicted(
; CHECK-NEXT:    br i1 %0, {{.*}}, !prof
; CHECK:         phi i32
; CHECK-NEXT:    select i1 %1, i32 %2, i32
; CHECK-NEXT:    br i1 %1, {{.*}}, !prof
define i32 @predicted(i1 %0, i1 %1, i32 %2, i32 %3) {
  br i1 %0, label %a, label %b, !prof !12
a:
  br label %b
b:
  %x = phi i32 [ %2, %a ], [ %3, %4 ]
  br i1 %1, label %c, label %d, !prof !13
c:
  br label %d
d:
  %y = phi i32 [ %2, %c ], [ %x, %b ]
  br i1 %1, label %e, label %f, !prof !14
e:
  br label %f
f:
  %z = phi i32 [ %2, %e ], [ %y, %d ]
  ret i32 %z
}
!12 = !{!"branch_weights", i32 1, i32 100}
!13 = !{!"branch_weights", !"expected", i32 1, i32 98}
!14 = !{!"branch_weights", !"expected", i32 2000, i32 1}

; What uses a phi that becomes a constant is folded, as no other pass may follow.
; CHECK-LABEL: @folded_users(
; CHECK-NEXT:    call void @use(i32 1)
; CHECK-NEXT:    call void @use(i32 9)
; CHECK-NEXT:    ret void
define void @folded_users(i1 %0) {
  br i1 %0, label %a, label %b
a:
  br label %b
b:
  %p = phi i8 [ 0, %1 ], [ 0, %a ]
  call void @use(i32 1)
  %t = trunc nuw i8 %p to i1
  %n = xor i1 %t, true
  br i1 %n, label %c, label %d
c:
  %x = zext i8 %p to i32
  %y = add i32 %x, 9
  call void @use(i32 %y)
  ret void
d:
  call void @use(i32 2)
  ret void
}
