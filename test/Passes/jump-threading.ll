; RUN: miniopt -verify -passes=jump-threading,simplifycfg -S %s -o - | FileCheck %s
; RUN: miniopt -passes=jump-threading -S %s -o - | FileCheck %s --check-prefix=ROUND

declare void @use(i32)
declare i32 @get()
declare void @once() noduplicate
declare i32 @__gxx_personality_v0(...)

; %a decides the branch, so it gets a copy of %m. The values of %m have two
; definitions then.
; CHECK-LABEL: @basic
; CHECK:       [[X:%.*]] = call i32 @get()
; CHECK-NEXT:  [[S:%.*]] = add i32 [[X]], %2
; CHECK-NEXT:  call void @use(i32 [[S]])
; CHECK-NEXT:  br label %[[T:.*]]
; CHECK:       [[Y:%.*]] = call i32 @get()
; CHECK-NEXT:  [[U:%.*]] = add i32 %1, %2
; CHECK-NEXT:  call void @use(i32 [[U]])
; CHECK-NEXT:  [[C:%.*]] = icmp eq i32 [[Y]], 0
; CHECK-NEXT:  br i1 [[C]], label %[[T]], label %[[E:.*]]
; CHECK:       [[T]]:
; CHECK-NEXT:  [[V:%.*]] = phi i32 {{.*}}[[S]]
; CHECK-NEXT:  call void @use(i32 [[V]])
; CHECK:       [[E]]:
; CHECK-DAG:   phi i32 [ [[U]], {{.*}} ], [ [[V]], %[[T]] ]
; CHECK-DAG:   phi i32 [ [[Y]], {{.*}} ], [ 7, %[[T]] ]
define i32 @basic(i1 %0, i32 %1, i32 %2) {
  br i1 %0, label %a, label %b
a:
  %x = call i32 @get()
  br label %m
b:
  %y = call i32 @get()
  br label %m
m:
  %p = phi i32 [ 0, %a ], [ %y, %b ]
  %q = phi i32 [ %x, %a ], [ %1, %b ]
  %s = add i32 %q, %2
  call void @use(i32 %s)
  %c = icmp eq i32 %p, 0
  br i1 %c, label %t, label %e
t:
  call void @use(i32 %s)
  br label %e
e:
  %r = phi i32 [ %p, %m ], [ 7, %t ]
  %z = add i32 %r, %s
  ret i32 %z
}

; %m1 is decided for %a, and so is %m2 for the copy of it. %k is unknown to the
; end. The default and two edges of one switch count as well.
; CHECK-LABEL: @chain
; CHECK-NEXT:  switch i32 %0, label %[[A:.*]] [
; CHECK-NEXT:    i32 1, label %[[C:.*]]
; CHECK-NEXT:    i32 2, label %[[C]]
; CHECK-NEXT:    i32 3, label %[[B:.*]]
; CHECK:       [[A]]:
; CHECK-NEXT:  call void @use(i32 100)
; CHECK-NEXT:  call void @use(i32 7)
; CHECK-NEXT:  call void @use(i32 103)
; CHECK-NEXT:  br label %[[Y:.*]]
; CHECK:       [[B]]:
; CHECK:       switch i32 %{{.*}}, label %[[M:.*]] [
; CHECK-NEXT:    i32 1, label %[[X:.*]]
; CHECK:       [[X]]:
; CHECK-NEXT:  call void @use(i32 102)
; CHECK-NEXT:  call void @use(i32 103)
; CHECK-NEXT:  call void @use(i32 105)
; CHECK-NEXT:  ret void
; CHECK:       [[M]]:
; CHECK-NEXT:  call void @use(i32 103)
; CHECK-NEXT:  br label %[[Y]]
; CHECK:       [[Y]]:
; CHECK-NEXT:  call void @use(i32 104)
; CHECK:       [[C]]:
; CHECK-NEXT:  call void @use(i32 1)
; CHECK-NEXT:  br label %[[X]]
define void @chain(i32 %0, i32 %k) {
  switch i32 %0, label %a [ i32 1, label %m1
                            i32 2, label %m1
                            i32 3, label %b ]
a:
  call void @use(i32 100)
  br label %m1
b:
  call void @use(i32 101)
  br label %m1
m1:
  %p = phi i32 [ 7, %a ], [ 1, %1 ], [ 1, %1 ], [ %k, %b ]
  %q = phi i1 [ true, %a ], [ false, %1 ], [ false, %1 ], [ true, %b ]
  call void @use(i32 %p)
  switch i32 %p, label %m2 [ i32 1, label %x
                             i32 2, label %x ]
x:
  call void @use(i32 102)
  br label %m2
m2:
  %r = phi i1 [ %q, %m1 ], [ false, %x ]
  call void @use(i32 103)
  br i1 %r, label %y, label %z
y:
  call void @use(i32 104)
  ret void
z:
  call void @use(i32 105)
  ret void
}

; Branches on %0 and %1 again: decided on the edge itself, and below a block that
; only one side of the branch leads to.
; CHECK-LABEL: @known
; CHECK-NEXT:  br i1 %0, label %{{.*}}, label %[[F:.*]]
; CHECK:       [[P:%.*]] = phi i32 [ 1, {{.*}} ], [ 2, {{.*}} ]
; CHECK-NEXT:  call void @use(i32 [[P]])
; CHECK-NEXT:  call void @use(i32 4)
; CHECK-NEXT:  br i1 %1, label %[[E:.*]], label
; CHECK:       [[F]]:
; CHECK-NEXT:  call void @use(i32 0)
; CHECK-NEXT:  br label %[[E]]
define void @known(i1 %0, i1 %1) {
  br i1 %0, label %a, label %m
a:
  call void @use(i32 0)
  br i1 %1, label %b, label %c
b:
  call void @use(i32 1)
  br label %m
c:
  call void @use(i32 2)
  br label %m
m:
  %p = phi i32 [ 0, %2 ], [ 1, %b ], [ 2, %c ]
  call void @use(i32 %p)
  br i1 %0, label %t, label %e
t:
  call void @use(i32 4)
  br i1 %1, label %e, label %f
e:
  call void @use(i32 5)
  ret void
f:
  call void @use(i32 6)
  ret void
}

; %0 is true in %a.
; CHECK-LABEL: @known_operand
; CHECK:       call void @use(i32 0)
; CHECK-NEXT:  call void @use(i32 2)
; CHECK-NEXT:  br label %[[T:.*]]
; CHECK:       call void @use(i32 1)
; CHECK-NEXT:  call void @use(i32 2)
; CHECK-NEXT:  br i1 %1, label %[[T]], label
define void @known_operand(i1 %0, i1 %1) {
  br i1 %0, label %a, label %b
a:
  call void @use(i32 0)
  br label %m
b:
  call void @use(i32 1)
  br label %m
m:
  %p = phi i1 [ %0, %a ], [ %1, %b ]
  call void @use(i32 2)
  br i1 %p, label %t, label %e
t:
  call void @use(i32 3)
  ret void
e:
  ret void
}

; Both sides of the branch on %0 lead to %m, and %a has a second predecessor.
; CHECK-LABEL: @unknown
; CHECK:       call void @use(i32 2)
; CHECK-NEXT:  br i1 %0,
; CHECK:       call void @use(i32 5)
; CHECK-NEXT:  br i1 %1,
define void @unknown(i1 %0, i1 %1, i1 %2) {
  br i1 %2, label %b, label %m
b:
  call void @use(i32 0)
  br i1 %0, label %m, label %m
m:
  call void @use(i32 2)
  br i1 %0, label %t, label %e
t:
  br i1 %1, label %a, label %c
c:
  call void @use(i32 3)
  br label %a
a:
  call void @use(i32 4)
  br i1 %2, label %g, label %e
g:
  call void @use(i32 5)
  br i1 %1, label %d, label %e
d:
  call void @use(i32 6)
  ret void
e:
  ret void
}

; The branch in %t is decided once the copy of %m for %b is there.
; CHECK-LABEL: @again
; CHECK:       call void @use(i32 1)
; CHECK-NEXT:  call void @use(i32 2)
; CHECK-NEXT:  call void @use(i32 3)
; CHECK-NEXT:  call void @use(i32 4)
; CHECK-NEXT:  ret void
define void @again(i1 %0, i1 %1) {
  %p = call i32 @get()
  %q = trunc i32 %p to i1
  br i1 %1, label %b, label %a
a:
  call void @use(i32 0)
  br label %m
b:
  call void @use(i32 1)
  br label %m
m:
  %r = phi i1 [ %q, %a ], [ true, %b ]
  call void @use(i32 2)
  br i1 %r, label %t, label %e
t:
  call void @use(i32 3)
  br i1 %1, label %d, label %e
d:
  call void @use(i32 4)
  ret void
e:
  ret void
}

; In the copy for %a, %s is %v, a value of a block that gets a copy too.
; CHECK-LABEL: @folded
; CHECK:       [[V0:%.*]] = call i32 @get()
; CHECK:       [[V1:%.*]] = call i32 @get()
; CHECK-NEXT:  br i1 %1,
; CHECK:       [[S0:%.*]] = phi i32 [ [[V1]], {{.*}} ], [ [[V0]], {{.*}} ]
; CHECK-NEXT:  call void @use(i32 2)
; CHECK-NEXT:  call void @use(i32 4)
; CHECK:       [[S1:%.*]] = add i32 [[V1]], [[V1]]
; CHECK:       icmp eq i32 [[V1]], 0
; CHECK:       [[S2:%.*]] = phi i32 [ [[S1]], {{.*}} ], [ [[S0]], {{.*}} ]
; CHECK:       [[S3:%.*]] = phi i32 [ [[S1]], {{.*}} ], [ [[S2]], {{.*}} ]
; CHECK-NEXT:  ret i32 [[S3]]
define i32 @folded(i1 %0, i1 %1) {
  br i1 %0, label %a, label %b
a:
  call void @use(i32 0)
  br label %m
b:
  call void @use(i32 1)
  br label %m
m:
  %p = phi i1 [ true, %a ], [ %1, %b ]
  %v = call i32 @get()
  br i1 %p, label %c, label %d
c:
  call void @use(i32 2)
  br label %n
d:
  call void @use(i32 3)
  br label %n
n:
  %q = phi i32 [ 0, %c ], [ %v, %d ]
  %s = add i32 %v, %q
  call void @use(i32 4)
  %t = icmp eq i32 %q, 0
  br i1 %t, label %f, label %e
f:
  call void @use(i32 5)
  br label %e
e:
  ret i32 %s
}

; All predecessors decide: %m is gone.
; CHECK-LABEL: @all
; CHECK:       call void @use(i32 0)
; CHECK-NEXT:  call void @use(i32 15)
; CHECK-NEXT:  call void @use(i32 2)
; CHECK:       [[S:%.*]] = mul i32 %1, 3
; CHECK-NEXT:  call void @use(i32 [[S]])
; CHECK-NEXT:  call void @use(i32 3)
; CHECK:       [[R:%.*]] = phi i32 [ 6, {{.*}} ], [ [[S]], {{.*}} ]
; CHECK-NEXT:  ret i32 [[R]]
define i32 @all(i1 %0, i32 %1) {
  br i1 %0, label %a, label %b
a:
  call void @use(i32 0)
  br label %m
b:
  call void @use(i32 1)
  br label %m
m:
  %p = phi i1 [ true, %a ], [ false, %b ]
  %q = phi i32 [ 5, %a ], [ %1, %b ]
  %s = mul i32 %q, 3
  call void @use(i32 %s)
  br i1 %p, label %c, label %d
c:
  call void @use(i32 2)
  br label %e
d:
  call void @use(i32 3)
  br label %e
e:
  %r = phi i32 [ 6, %c ], [ %s, %d ]
  ret i32 %r
}

; Loops keep their header, and the edges to it.
; CHECK-LABEL: @loop
; CHECK:       phi i32 [ 0, %1 ]
; CHECK:       phi i1 [ true, {{.*}} ], [ %0, {{.*}} ]
; CHECK:       br i1
define void @loop(i1 %0) {
  br label %h
h:
  %i = phi i32 [ 0, %1 ], [ %j, %l ]
  call void @use(i32 %i)
  %c = icmp eq i32 %i, 0
  br i1 %c, label %a, label %b
a:
  call void @use(i32 1)
  br label %l
b:
  %g = call i32 @get()
  br label %l
l:
  %p = phi i1 [ true, %a ], [ %0, %b ]
  %j = phi i32 [ 2, %a ], [ %g, %b ]
  call void @use(i32 3)
  br i1 %p, label %h, label %e
e:
  ret void
}

; Too large, a call that may not be copied, a landing pad.
; CHECK-LABEL: @stay
; CHECK:       phi i1 [ true, {{.*}} ], [ %1, {{.*}} ]
; CHECK:       call void @use(i32 5)
; CHECK:       phi i1 [ false, {{.*}} ], [ %1, {{.*}} ]
; CHECK-NEXT:  call void @once()
; CHECK:       phi i1 [ true, {{.*}} ], [ %1, {{.*}} ]
; CHECK-NEXT:  landingpad
define void @stay(i1 %0, i1 %1) personality ptr @__gxx_personality_v0 {
  br i1 %0, label %a, label %b
a:
  call void @use(i32 1)
  br label %m
b:
  call void @use(i32 2)
  br label %m
m:
  %p = phi i1 [ true, %a ], [ %1, %b ]
  call void @use(i32 3)
  call void @use(i32 4)
  call void @use(i32 5)
  br i1 %p, label %c, label %d
c:
  call void @use(i32 6)
  br label %n
d:
  call void @use(i32 7)
  br label %n
n:
  %q = phi i1 [ false, %c ], [ %1, %d ]
  call void @once()
  br i1 %q, label %f, label %g
f:
  invoke void @use(i32 8) to label %h unwind label %u
g:
  invoke void @use(i32 9) to label %h unwind label %u
h:
  ret void
u:
  %r = phi i1 [ true, %f ], [ %1, %g ]
  %l = landingpad { ptr, i32 } cleanup
  br i1 %r, label %v, label %w
v:
  call void @use(i32 10)
  br label %w
w:
  resume { ptr, i32 } %l
}

; %s is copied for %r. Then %q is its only predecessor, but it does not dominate
; %p anymore, where %1 is still not known.
; CHECK-LABEL: @no_longer_dominates
; CHECK:         br i1 %0,
; CHECK:         br i1 %1,
; CHECK:         call void @use(i32 3)
; CHECK-NEXT:    call void @once()
; CHECK-NEXT:    br i1 %1,
define void @no_longer_dominates(i1 %0, i1 %1, i1 %2) {
  br i1 %0, label %q, label %r
q:
  call void @use(i32 1)
  br i1 %1, label %s, label %exit
r:
  call void @use(i32 2)
  br label %s
s:
  %x = phi i1 [ %2, %q ], [ true, %r ]
  br i1 %x, label %a, label %exit
a:
  call void @use(i32 3)
  call void @once()
  br label %p
p:
  br i1 %1, label %t, label %e
t:
  call void @use(i32 4)
  br label %exit
e:
  call void @use(i32 5)
  br label %exit
exit:
  ret void
}

; A flag that is false until a comparison is true. The blocks %m1 to %m3 are threaded in one round: at the end of %t1, the
; flag of %m0 is that of its copy for %t1.
; ROUND-LABEL: @flag_chain(
; ROUND:         phi i1 [ %{{.*}} ], [ false, %{{.*}} ]
; CHECK-LABEL: @flag_chain(
; CHECK-COUNT-4: icmp
; CHECK-NOT:     icmp
; CHECK-NOT:     select
; CHECK:       }
define i32 @flag_chain(i32 %0, i32 %1) {
  %c0 = icmp eq i32 %0, 10
  br i1 %c0, label %s0, label %m0
s0:
  br label %m0
m0:
  %f0 = phi i1 [ false, %2 ], [ true, %s0 ]
  %v0 = phi i32 [ undef, %2 ], [ 1, %s0 ]
  br i1 %f0, label %m1, label %t1
t1:
  %c1 = icmp eq i32 %1, 11
  br i1 %c1, label %s1, label %m1
s1:
  br label %m1
m1:
  %f1 = phi i1 [ %f0, %m0 ], [ %f0, %t1 ], [ true, %s1 ]
  %v1 = phi i32 [ %v0, %m0 ], [ %v0, %t1 ], [ 2, %s1 ]
  br i1 %f1, label %m2, label %t2
t2:
  %c2 = icmp eq i32 %0, 12
  br i1 %c2, label %s2, label %m2
s2:
  br label %m2
m2:
  %f2 = phi i1 [ %f1, %m1 ], [ %f1, %t2 ], [ true, %s2 ]
  %v2 = phi i32 [ %v1, %m1 ], [ %v1, %t2 ], [ 3, %s2 ]
  br i1 %f2, label %m3, label %t3
t3:
  %c3 = icmp eq i32 %1, 13
  br i1 %c3, label %s3, label %m3
s3:
  br label %m3
m3:
  %f3 = phi i1 [ %f2, %m2 ], [ %f2, %t3 ], [ true, %s3 ]
  %v3 = phi i32 [ %v2, %m2 ], [ %v2, %t3 ], [ 4, %s3 ]
  br i1 %f3, label %yes, label %no
yes:
  ret i32 %v3
no:
  ret i32 9
}

; %f may have either value in %t2, as %t1 also leads there.
; CHECK-LABEL: @flag_of_two_ways(
; CHECK:         [[F:%.*]] = phi i1 [ true, %2 ], [ false, %{{.*}} ]
; CHECK:         call void @use(i32 2)
; CHECK-NEXT:    br i1 [[F]],
define i32 @flag_of_two_ways(i1 %0, i1 %1) {
  br i1 %0, label %s0, label %m0
s0:
  br label %m0
m0:
  %f = phi i1 [ false, %2 ], [ true, %s0 ]
  br i1 %f, label %m1, label %t1
t1:
  call void @use(i32 1)
  br i1 %1, label %m1, label %no
m1:
  %x = call i32 @get()
  %c = icmp eq i32 %x, 5
  br i1 %c, label %m2, label %t2
t2:
  call void @use(i32 2)
  br label %m2
m2:
  %g = phi i1 [ true, %m1 ], [ %f, %t2 ]
  br i1 %g, label %yes, label %no
yes:
  ret i32 1
no:
  ret i32 0
}

; %f is false in %d, but true in the copy of %d for %c, which also leads to %g.
; CHECK-LABEL: @flag_below_threaded(
; CHECK:         [[H:%.*]] = phi i1 [ %0, %{{.*}} ], [ true, %{{.*}} ]
; CHECK-NEXT:    [[Z:%.*]] = zext i1 [[H]] to i32
; CHECK-NEXT:    call void @use(i32 [[Z]])
define void @flag_below_threaded(i1 %0) {
  br i1 %0, label %b, label %a
a:
  br label %b
b:
  %f = phi i1 [ %0, %1 ], [ false, %a ]
  br i1 %f, label %c, label %d
c:
  br label %d
d:
  br i1 %f, label %g, label %e
e:
  br label %g
g:
  %h = phi i1 [ %f, %d ], [ true, %e ]
  br i1 %h, label %j, label %i
i:
  br label %j
j:
  %z = zext i1 %h to i32
  call void @use(i32 %z)
  ret void
}
