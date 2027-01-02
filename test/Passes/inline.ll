; RUN: miniopt -verify -passes=inline %s -o %t.out.bc
; RUN: opt -passes=verify -S %t.out.bc | FileCheck %s --implicit-check-not='define internal'
; RUN: miniopt -threads=3 -passes=loop-vectorize,inline,gvn -S %s -o - | FileCheck %s --check-prefix=GVN

declare void @g()
declare void @use(ptr)
declare void @use_int(i32)
declare i32 @__gxx_personality_v0(...)
declare i32 @other_personality(...)

; --- The copy ---

; Both calls of @add_one go, and so does the function.
define internal i32 @add_one(i32 %x) {
  %r = add nsw i32 %x, 1
  ret i32 %r
}
; CHECK-LABEL: define i32 @straight(
; CHECK-NEXT:    %2 = add nsw i32 %0, 1
; CHECK-NEXT:    %3 = add nsw i32 %2, 1
; CHECK-NEXT:    ret i32 %3
define i32 @straight(i32 %0) {
  %a = call i32 @add_one(i32 %0)
  %b = tail call i32 @add_one(i32 %a)
  ret i32 %b
}

; The slot of the callee goes to the entry block, the tail call loses its marker.
define internal i32 @slot_and_returns(i1 %c, i32 %v) {
  %slot = alloca i32
  br i1 %c, label %yes, label %no
yes:
  call void @use(ptr %slot)
  tail call void @g()
  %l = load i32, ptr %slot
  ret i32 %l
no:
  ret i32 %v
}
; CHECK-LABEL: define i32 @in_loop(
; CHECK-NEXT:    [[SLOT:%.*]] = alloca i32
; CHECK:         br i1 %0, label %[[#YES:]], label %[[#NO:]]
; CHECK:         [[R:%.*]] = phi i32 [ %1, %[[#NO]] ], [ [[L:%.*]], %[[#YES]] ]
; CHECK-NEXT:    call void @use_int(
; CHECK-NEXT:    icmp eq i32 [[R]], 5
; CHECK:       [[#NO]]:
; CHECK-NEXT:    br label %[[#REST:]]
; CHECK:       [[#YES]]:
; CHECK-NEXT:    call void @use(ptr [[SLOT]])
; CHECK-NEXT:    {{^ *}}call void @g()
; CHECK-NEXT:    [[L]] = load i32, ptr [[SLOT]]
; CHECK-NEXT:    br label %[[#REST]]
define i32 @in_loop(i1 %0, i32 %1) {
  br label %loop
loop:
  %i = phi i32 [ 0, %2 ], [ %r, %loop ]
  %r = call i32 @slot_and_returns(i1 %0, i32 %1)
  call void @use_int(i32 %i)
  %c = icmp eq i32 %r, 5
  br i1 %c, label %exit, label %loop
exit:
  ret i32 %i
}

; Nothing comes back: the rest of the caller goes.
define internal i32 @stops() {
  call void @g()
  unreachable
}
; CHECK-LABEL: define i32 @no_return(
; CHECK-NEXT:    call void @g()
; CHECK-NEXT:    unreachable
; CHECK-NEXT:  }
define i32 @no_return() {
  %r = call i32 @stops()
  call void @use_int(i32 %r)
  ret i32 %r
}

; Only what runs with the constant is copied: one of the two edges of the switch
; to %both, and none of the calls of @use_int.
define internal i32 @by_case(i32 %n, i32 %v) {
  %n1 = add i32 %n, 1
  switch i32 %n1, label %default [
    i32 1, label %other
    i32 2, label %both
    i32 3, label %both
  ]
other:
  call void @use_int(i32 %n1)
  br label %default
both:
  %p = phi i32 [ %v, %0 ], [ %v, %0 ]
  br label %default
default:
  %q = phi i32 [ 7, %0 ], [ %p, %both ], [ 8, %other ]
  %k = phi i32 [ 7, %0 ], [ 9, %both ], [ 8, %other ]
  call void @g()
  %s = add i32 %q, %k
  ret i32 %s
}
; CHECK-LABEL: define i32 @known_case(
; CHECK-NOT:     switch
; CHECK-NOT:     @use_int
; CHECK:         [[P:%.*]] = phi i32 [ %0, %1 ]
; CHECK:         [[Q:%.*]] = phi i32 [ [[P]], %{{.*}} ]
; CHECK-NEXT:    call void @g()
; CHECK-NEXT:    add i32 [[Q]], 9
define i32 @known_case(i32 %0) {
  %r = call i32 @by_case(i32 1, i32 %0)
  ret i32 %r
}

; The constant does not decide %p, and the switch keeps its cases. The call that
; does not run has no copy.
; CHECK-LABEL: define i32 @unknown_case(
; CHECK:         switch i32 %0, label
; CHECK-NEXT:      i32 7, label
; CHECK-NEXT:      i32 8, label
; CHECK-NEXT:    ]
; CHECK:         [[P:%.*]] = phi i32
; CHECK-NEXT:    [[Q:%.*]] = mul i32 [[P]], 3
; CHECK-NOT:     @over
; CHECK:       }
define i32 @cases(i32 %n, i1 %c) {
  switch i32 %n, label %a [
    i32 7, label %b
    i32 8, label %a
  ]
a:
  br label %b
b:
  %p = phi i32 [ 5, %0 ], [ 6, %a ]
  %q = mul i32 %p, 3
  br i1 %c, label %d, label %e
d:
  call void @over(i1 %c)
  ret i32 5
e:
  ret i32 %q
}
define i32 @unknown_case(i32 %0) {
  %r = call i32 @cases(i32 %0, i1 false)
  ret i32 %r
}

; Neither %i nor its test is known, though each comes from a constant first.
; CHECK-LABEL: define void @known_bound(
; CHECK:         [[I:%.*]] = phi i32 [ {{.*}}, %{{.*}} ], [ {{.*}}, %{{.*}} ]
; CHECK:         icmp eq i32 [[I]], 9
define void @known_bound() {
  call void @count(i32 8)
  ret void
}
define void @count(i32 %n) {
  %m = add i32 %n, 1
  br label %loop
loop:
  %i = phi i32 [ 0, %0 ], [ %j, %again ]
  %c = icmp eq i32 %i, %m
  br i1 %c, label %exit, label %again
again:
  call void @g()
  %j = add i32 %i, 1
  br label %loop
exit:
  ret void
}

; Each has its own mask.
; CHECK-LABEL: define <2 x i32> @shuffles(
; CHECK-NEXT:    shufflevector <2 x i32> %0, <2 x i32> %1, <2 x i32> <i32 1, i32 2>
; CHECK-NEXT:    shufflevector <2 x i32> %{{.*}}, <2 x i32> %{{.*}}, <2 x i32> <i32 3, i32 0>
define <2 x i32> @shuffles(<2 x i32> %0, <2 x i32> %1) {
  %a = shufflevector <2 x i32> %0, <2 x i32> %1, <2 x i32> <i32 1, i32 2>
  %b = call <2 x i32> @shuffle(<2 x i32> %a, <2 x i32> %0)
  ret <2 x i32> %b
}
define <2 x i32> @shuffle(<2 x i32> %a, <2 x i32> %b) {
  %s = shufflevector <2 x i32> %a, <2 x i32> %b, <2 x i32> <i32 3, i32 0>
  ret <2 x i32> %s
}

; --- Exceptions ---

define internal i32 @throws(i32 %x) personality ptr @__gxx_personality_v0 {
  call void @g()
  call void @g() nounwind
  invoke void @use_int(i32 %x) to label %ok unwind label %lp
ok:
  ret i32 %x
lp:
  %e = landingpad { ptr, i32 } cleanup catch ptr @g
  call void @use_int(i32 3)
  resume { ptr, i32 } %e
}
; CHECK-LABEL: define i32 @invoked(
; CHECK-NEXT:    invoke void @g()
; CHECK-NEXT:            to label %[[#A1:]] unwind label %[[#PAD:]]
; CHECK:       [[#B0:]]:
; CHECK-NEXT:    invoke void @g()
; CHECK-NEXT:            to label %[[#B1:]] unwind label %[[#PAD]]
; CHECK:         ret i32 %0
; CHECK:       [[#PAD]]:
; CHECK-NEXT:    [[P:%.*]] = phi i32 [ 1, %[[#A2:]] ], [ 2, %[[#B2:]] ], [ 2, %[[#B0]] ], [ 1, %1 ]
; CHECK-NEXT:    [[E:%.*]] = landingpad { ptr, i32 }
; CHECK-NEXT:            catch ptr null
; CHECK-NEXT:    br label %[[#BODY:]]
; CHECK:       [[#B2]]:
; CHECK-NEXT:    [[EB:%.*]] = landingpad { ptr, i32 }
; CHECK-NEXT:            cleanup
; CHECK-NEXT:            catch ptr @g
; CHECK-NEXT:            catch ptr null
; CHECK-NEXT:    invoke void @use_int(i32 3)
; CHECK-NEXT:            to label %[[#B3:]] unwind label %[[#PAD]]
; CHECK:       [[#B1]]:
; CHECK-NEXT:    call void @g()
; CHECK-NEXT:    invoke void @use_int(i32 %0)
; CHECK-NEXT:            to label %{{.*}} unwind label %[[#B2]]
; CHECK:       [[#B3]]:
; CHECK-NEXT:    br label %[[#BODY]]
; CHECK:       [[#BODY]]:
; CHECK-NEXT:    [[Q:%.*]] = phi i32 [ [[P]], %[[#PAD]] ], [ 2, %[[#B3]] ], [ 1, %[[#A3:]] ]
; CHECK-NEXT:    [[EE:%.*]] = phi { ptr, i32 } [ [[E]], %[[#PAD]] ], [ [[EB]], %[[#B3]] ], [ [[EA:%.*]], %[[#A3]] ]
; CHECK-NEXT:    call void @use_int(i32 [[Q]])
; CHECK-NEXT:    extractvalue { ptr, i32 } [[EE]], 1
; CHECK:       [[#A2]]:
; CHECK-NEXT:    [[EA]] = landingpad
; CHECK:       [[#A1]]:
; CHECK-NEXT:    call void @g()
; CHECK:       [[#A3]]:
; CHECK-NEXT:    br label %[[#BODY]]
define i32 @invoked(i32 %0) personality ptr @__gxx_personality_v0 {
  %a = invoke i32 @throws(i32 %0) to label %next unwind label %lp
next:
  %b = invoke i32 @throws(i32 %a) to label %done unwind label %lp
done:
  ret i32 %b
lp:
  %p = phi i32 [ 1, %1 ], [ 2, %next ]
  %e = landingpad { ptr, i32 } catch ptr null
  call void @use_int(i32 %p)
  %s = extractvalue { ptr, i32 } %e, 1
  ret i32 %s
}
; The call is no invoke, and the caller gets the personality.
; CHECK-LABEL: define i32 @called(i32 %0) personality ptr @__gxx_personality_v0 {
; CHECK-NEXT:    call void @g()
; CHECK-NEXT:    call void @g()
; CHECK-NEXT:    invoke void @use_int(
; CHECK:                 cleanup
; CHECK-NEXT:            catch ptr @g
; CHECK-NEXT:    call void @use_int(i32 3)
; CHECK-NEXT:    resume
define i32 @called(i32 %0) {
  %a = call i32 @throws(i32 %0)
  ret i32 %a
}
; The exception is used in other blocks, one of them with a phi, and the outer
; pad is the only cleanup.
; CHECK-LABEL: define void @pad_uses(
; CHECK:         phi { ptr, i32 } [ [[E:%.*]], %{{.*}} ], [ [[E]], %{{.*}} ]
; CHECK-NEXT:    resume
; CHECK:         landingpad { ptr, i32 }
; CHECK-NEXT:            cleanup
; CHECK-NEXT:            catch ptr @use
; CHECK:         [[E]] = phi { ptr, i32 } [
; CHECK-NEXT:    br i1 %0,
define void @catches() personality ptr @__gxx_personality_v0 {
  invoke void @g() to label %ok unwind label %lp
ok:
  ret void
lp:
  %e = landingpad { ptr, i32 } catch ptr @use
  resume { ptr, i32 } %e
}
define void @pad_uses(i1 %0) personality ptr @__gxx_personality_v0 {
  invoke void @catches() to label %ok unwind label %lp
ok:
  ret void
lp:
  %e = landingpad { ptr, i32 } cleanup
  br i1 %0, label %a, label %b
a:
  call void @g()
  br label %b
b:
  %p = phi { ptr, i32 } [ %e, %lp ], [ %e, %a ]
  resume { ptr, i32 } %p
}
define internal i32 @two_returns(i1 %c) {
  br i1 %c, label %a, label %b
a:
  ret i32 1
b:
  call void @g()
  ret i32 2
}
; The returns meet in a new block.
; CHECK-LABEL: define i32 @merged(
; CHECK:         [[P:%.*]] = phi i32 [ [[A:%.*]], %[[#MEET:]] ]
; CHECK-NEXT:    ret i32 [[P]]
; CHECK:       [[#MEET]]:
; CHECK-NEXT:    [[A]] = phi i32 [ 2, %{{.*}} ], [ 1, %{{.*}} ]
define i32 @merged(i1 %0) personality ptr @other_personality {
  %a = invoke i32 @two_returns(i1 %0) to label %next unwind label %lp
next:
  %p = phi i32 [ %a, %1 ]
  ret i32 %p
lp:
  %e = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %e
}

; The second store may write what the first load read, if %0 == %2.
; CHECK-LABEL: define i32 @scopes_twice(
; CHECK-NEXT:    store i32 7, ptr %0, align 4{{$}}
; CHECK-NEXT:    [[A:%.*]] = load i32, ptr %1, align 4, !nontemporal ![[#]]{{$}}
; CHECK-NEXT:    store i32 [[A]], ptr %1, align 4{{$}}
; CHECK-NEXT:    [[B:%.*]] = load i32, ptr %2, align 4, !nontemporal ![[#]]{{$}}
; CHECK-NEXT:    ret i32 [[B]]
define i32 @scopes_twice(ptr %0, ptr %1, ptr %2) {
  %a = call i32 @scopes(ptr %0, ptr %1, i32 7)
  %b = call i32 @scopes(ptr %1, ptr %2, i32 %a)
  ret i32 %b
}
; CHECK-LABEL: define i32 @scopes(
; CHECK-NEXT:    store {{.*}}, !noalias
; CHECK-NEXT:    load {{.*}}, !alias.scope
define i32 @scopes(ptr %p, ptr %q, i32 %n) {
  store i32 %n, ptr %p, !noalias !24
  %v = load i32, ptr %q, !alias.scope !24, !nontemporal !27
  ret i32 %v
}

; --- What stays a call ---

; CHECK-LABEL: define i32 @refused(
; CHECK-COUNT-17: call {{.*}}@no_
; CHECK-NEXT:  ret i32 0
define i32 @refused(ptr %0, i32 %1) personality ptr @__gxx_personality_v0 {
  call void @no_attribute()
  call void @no_replaceable()
  call void @no_byval(ptr byval(i64) %0)
  call void @no_dynamic_slot(i32 %1)
  call void @no_late_slot()
  call void @no_setjmp(ptr %0)
  call void @no_setjmp_invoke(ptr %0)
  call void (...) @no_va_start()
  call void @no_other_type(i32 1)
  call void @no_other_features()
  call void @no_other_personality()
  call void @no_call_attribute() noinline
  call void @no_musttail()
  call void @no_duplicate()
  call void @no_gc()
  call void @no_shadow_stack()
  call void @no_signed_return()
  ret i32 0
}
define void @no_attribute() noinline {
  ret void
}
define weak void @no_replaceable() {
  ret void
}
define void @no_byval(ptr byval(i64) %p) {
  call void @use(ptr %p)
  ret void
}
define void @no_dynamic_slot(i32 %n) {
  %p = alloca i8, i32 %n
  call void @use(ptr %p)
  ret void
}
define void @no_late_slot() {
  br label %b
b:
  %p = alloca i8
  call void @use(ptr %p)
  ret void
}
declare i32 @setjmp(ptr) returns_twice
define void @no_setjmp(ptr %p) {
  call i32 @setjmp(ptr %p) returns_twice
  ret void
}
define void @no_setjmp_invoke(ptr %p) personality ptr @__gxx_personality_v0 {
  invoke i32 @setjmp(ptr %p) to label %next unwind label %unwind
next:
  ret void
unwind:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
}
declare void @llvm.va_start.p0(ptr)
define void @no_va_start(...) {
  %p = alloca [24 x i8]
  call void @llvm.va_start.p0(ptr %p)
  ret void
}
define void @no_other_type() {
  ret void
}
define void @no_other_features() "target-features"="+avx2" {
  ret void
}
define void @no_other_personality() personality ptr @other_personality {
  ret void
}
define void @no_call_attribute() {
  ret void
}
define void @no_musttail() {
  musttail call void @g()
  ret void
}
define void @no_duplicate() {
  call void @g() noduplicate
  ret void
}
define void @no_gc() gc "shadow-stack" {
  ret void
}
define void @no_shadow_stack() shadowcallstack {
  ret void
}
define void @no_signed_return() "sign-return-address"="all" {
  ret void
}

; CHECK-LABEL: define void @must_be_tail(
; CHECK-NEXT:    musttail call void @no_call_attribute()
define void @must_be_tail() {
  musttail call void @no_call_attribute()
  ret void
}

; A copied call can get its callee from an argument.
; CHECK-LABEL: define void @known_callee(
; CHECK-NEXT:    call void @no_attribute()
; CHECK-NEXT:    ret void
define void @known_callee() {
  call void @by_pointer(ptr @no_attribute)
  ret void
}
define void @by_pointer(ptr %f) {
  call void %f()
  ret void
}
; CHECK-LABEL: define void @known_callee_2(
; CHECK-NEXT:    call void @no_attribute()
; CHECK-NEXT:    ret void
define void @known_callee_2() {
  call void @known_callee()
  ret void
}

; The last callee brings a personality and an attribute, the first has another
; personality.
; CHECK-LABEL: define void @personalities() #[[#NULL:]] personality ptr @__gxx_personality_v0 {
; CHECK-NEXT:    call void @no_other_personality()
; CHECK-NEXT:    ret void
define void @personalities() {
  call void @no_other_personality()
  call void @null_is_valid()
  ret void
}
define void @null_is_valid() null_pointer_is_valid personality ptr @__gxx_personality_v0 {
  ret void
}
; In the caller, the access says no longer that %0 is not null.
; GVN-LABEL: define i1 @null_test(
; GVN:         icmp eq ptr %0, null
define i1 @null_test(ptr %0) {
  store i32 0, ptr %0
  call void @null_is_valid()
  %c = icmp eq ptr %0, null
  ret i1 %c
}

; One call of the cycle is copied. What it is copied into calls itself then, and
; is not copied.
; CHECK-LABEL: define void @cycle(
; CHECK-NEXT:  call void @cycle_a()
; CHECK-NEXT:  ret void
define void @cycle() {
  call void @cycle_a()
  ret void
}
define void @cycle_a() {
  call void @g()
  call void @cycle_b()
  ret void
}
define void @cycle_b() {
  call void @use_int(i32 5)
  call void @cycle_a()
  ret void
}

; A function on a cycle of calls, of one or more, gets no callee with more than
; 1024 bytes of slots, unless it is always_inline.
; CHECK-LABEL: define void @calls_itself(
; CHECK-NEXT:    alloca [1024 x i8]
; CHECK-NEXT:    alloca i64
; CHECK-NEXT:    alloca [1020 x i8]
; CHECK-NEXT:    call void @large_slots()
; CHECK-NOT:     large_slots
; CHECK:         call void @calls_itself()
define void @calls_itself() {
  call void @large_slots()
  call void @small_slot()
  call void @large_slots() alwaysinline
  call void @calls_itself()
  ret void
}
; CHECK-LABEL: define void @cycle_of_3(
; CHECK:         call void @large_slots()
; CHECK-LABEL: define void @cycle_of_3_b(
; CHECK:         call void @large_slots()
; CHECK-LABEL: define void @cycle_of_3_c(
; CHECK:         call void @large_slots()
define void @cycle_of_3() {
  call void @cycle_of_3_b() noinline
  call void @large_slots()
  ret void
}
define void @cycle_of_3_b() {
  call void @cycle_of_3_c() noinline
  call void @large_slots()
  ret void
}
define void @cycle_of_3_c() {
  call void @cycle_of_3() noinline
  call void @large_slots()
  ret void
}
define void @above_cycles() {
  call void @calls_cycles() noinline
  ret void
}
; CHECK-LABEL: define void @calls_cycles(
; CHECK-NOT:     large_slots
; CHECK:         ret void
define void @calls_cycles() {
  call void @cycle_of_3_b() noinline
  call void @calls_itself() noinline
  call void @large_slots()
  ret void
}
define void @small_slot() {
  %p = alloca [1024 x i8]
  call void @use(ptr %p)
  ret void
}
define void @large_slots() {
  %p = alloca [1020 x i8]
  %q = alloca i64
  call void @use(ptr %p)
  call void @use(ptr %q)
  ret void
}

; A cycle that nothing calls goes. A function whose address is taken stays, and
; so does one whose group has another member.
define internal void @dead_a() {
  call void @dead_b()
  ret void
}
define internal void @dead_b() {
  call void @dead_a()
  ret void
}
@table = global ptr @kept_by_table
; CHECK-NOT: @dead_
; CHECK: define linkonce_odr void @kept_by_table(
define linkonce_odr void @kept_by_table() {
  ret void
}
; A call that passes the function. That of @not_kept is gone.
define void @passes_it() {
  call void @use(ptr @kept_by_argument)
  call void @not_kept(ptr @not_kept)
  ret void
}
define internal void @not_kept(ptr %f) {
  ret void
}
; CHECK: define internal void @kept_by_argument(
define internal void @kept_by_argument(ptr %f) {
  ret void
}
$group = comdat any
; CHECK: define linkonce_odr void @kept_by_group(
define linkonce_odr void @kept_by_group() comdat($group) {
  ret void
}
define void @other_member() comdat($group) {
  ret void
}

; @cycle_first is finished before @cycle_second. A caller that inlines it does
; not wait for @cycle_second, so it cannot look at that.
define i32 @cycle_second(i32 %x) {
  %r = call i32 @cycle_first(i32 %x)
  ret i32 %r
}

define i32 @cycle_first(i32 %x) {
  %y = add i32 %x, 1
  %r = call i32 @cycle_second(i32 %y)
  ret i32 %r
}

define i32 @cycle_caller(i32 %x) {
; CHECK-LABEL: @cycle_caller(
; CHECK-NEXT:    [[Y:%.*]] = add i32 %0, 1
; CHECK-NEXT:    [[R:%.*]] = call i32 @cycle_second(i32 [[Y]])
; CHECK-NEXT:    ret i32 [[R]]
  %r = call i32 @cycle_first(i32 %x)
  ret i32 %r
}

; --- The decision ---

; A call costs 30 and 5 for each argument, and so much is saved without it.
declare void @w(...)

; CHECK-LABEL: define void @limits(
; CHECK-NOT:     @under
; CHECK:         call void @over(i1 %0)
; CHECK-NEXT:    call void @over_block()
; CHECK-NOT:     @hint
; CHECK:       }
define void @limits(i1 %0) {
  call void @under(i1 %0)
  call void @under_block()
  call void @over(i1 %0)
  call void @over_block()
  call void @hint(i1 %0)
  ret void
}
; 225 is the limit, and half more for a single block.
define void @under(i1 %c) {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  br i1 %c, label %a, label %b
a:
  br label %b
b:
  ret void
}
define void @over(i1 %c) {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  br i1 %c, label %a, label %b
a:
  br label %b
b:
  ret void
}
define void @under_block() {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}
define void @over_block() {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}
define void @hint(i1 %c) inlinehint {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  br i1 %c, label %a, label %b
a:
  br label %b
b:
  ret void
}

; Rarely reached: before the end of the program, and one way of 61 unless it is
; in a loop.
; llvm.is.constant counts as false, and the blocks that only its true successor leads to cost nothing.
; CHECK-LABEL: define void @is_constant(
; CHECK-NOT:     @if_constant
; CHECK:         call void @if_not_constant(i32 %0)
; CHECK-NEXT:    call void @after_constant(i32 %0)
; CHECK-NEXT:    ret void
define void @is_constant(i32 %0) {
  call void @if_constant(i32 %0)
  call void @if_not_constant(i32 %0)
  call void @after_constant(i32 %0)
  ret void
}
declare i1 @llvm.is.constant.i32(i32)
define void @if_constant(i32 %x) {
  %c = call i1 @llvm.is.constant.i32(i32 %x)
  br i1 %c, label %yes, label %end
yes:
  %d = icmp eq i32 %x, 1
  br i1 %d, label %one, label %other
one:
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  br label %join
other:
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  br label %join
join:
  br label %end
end:
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  ret void
}
define void @if_not_constant(i32 %x) {
  %c = call i1 @llvm.is.constant.i32(i32 %x)
  br i1 %c, label %end, label %no
no:
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  br label %end
end:
  ret void
}
define void @after_constant(i32 %x) {
  %c = call i1 @llvm.is.constant.i32(i32 %x)
  br i1 %c, label %yes, label %end
yes:
  call void @use_int(i32 %x)
  br label %end
end:
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  call void @g()
  ret void
}

; CHECK-LABEL: define void @rare(
; CHECK:         call void @medium(i32 1)
; CHECK:         call void @medium(i32 2)
; CHECK-COUNT-3: call void @use_int(i32 3)
; CHECK:         call void @medium(i32 5)
; CHECK-COUNT-3: call void @use_int(i32 4)
; CHECK-NEXT:    call void @cold_function()
define void @rare(i32 %0) personality ptr @__gxx_personality_v0 {
  switch i32 %0, label %rare [
    i32 0, label %often i32 1, label %often i32 2, label %often i32 3, label %often i32 4, label %often i32 5, label %often i32 6, label %often i32 7, label %often i32 8, label %often i32 9, label %often i32 10, label %often i32 11, label %often i32 12, label %often i32 13, label %often i32 14, label %often i32 15, label %often i32 16, label %often i32 17, label %often i32 18, label %often i32 19, label %often i32 20, label %often i32 21, label %often i32 22, label %often i32 23, label %often i32 24, label %often i32 25, label %often i32 26, label %often i32 27, label %often i32 28, label %often i32 29, label %often i32 30, label %often i32 31, label %often i32 32, label %often i32 33, label %often i32 34, label %often i32 35, label %often i32 36, label %often i32 37, label %often i32 38, label %often i32 39, label %often i32 40, label %often i32 41, label %often i32 42, label %often i32 43, label %often i32 44, label %often i32 45, label %often i32 46, label %often i32 47, label %often i32 48, label %often i32 49, label %often i32 50, label %often i32 51, label %often i32 52, label %often i32 53, label %often i32 54, label %often i32 55, label %often i32 56, label %often i32 57, label %often i32 58, label %often i32 59, label %often
  ]
often:
  %c = icmp eq i32 %0, 5
  br i1 %c, label %end, label %loop
end:
  call void @medium(i32 1)
  unreachable
rare:
  call void @medium(i32 2)
  br label %loop
loop:
  %i = phi i32 [ 0, %rare ], [ 0, %often ], [ %j, %latch ]
  switch i32 %0, label %again [
    i32 0, label %other i32 1, label %other i32 2, label %other i32 3, label %other i32 4, label %other i32 5, label %other i32 6, label %other i32 7, label %other i32 8, label %other i32 9, label %other i32 10, label %other i32 11, label %other i32 12, label %other i32 13, label %other i32 14, label %other i32 15, label %other i32 16, label %other i32 17, label %other i32 18, label %other i32 19, label %other i32 20, label %other i32 21, label %other i32 22, label %other i32 23, label %other i32 24, label %other i32 25, label %other i32 26, label %other i32 27, label %other i32 28, label %other i32 29, label %other i32 30, label %other i32 31, label %other i32 32, label %other i32 33, label %other i32 34, label %other i32 35, label %other i32 36, label %other i32 37, label %other i32 38, label %other i32 39, label %other i32 40, label %other i32 41, label %other i32 42, label %other i32 43, label %other i32 44, label %other i32 45, label %other i32 46, label %other i32 47, label %other i32 48, label %other i32 49, label %other i32 50, label %other i32 51, label %other i32 52, label %other i32 53, label %other i32 54, label %other i32 55, label %other i32 56, label %other i32 57, label %other i32 58, label %other i32 59, label %other
  ]
other:
  br label %latch
again:
  call void @medium(i32 3)
  br label %latch
latch:
  %j = add i32 %i, 1
  %d = icmp eq i32 %j, 100
  br i1 %d, label %exit, label %loop
exit:
  invoke void @g() to label %done unwind label %lp
lp:
  %e = landingpad { ptr, i32 } cleanup
  call void @medium(i32 5)
  resume { ptr, i32 } %e
done:
  call void @medium(i32 4)
  call void @cold_function()
  ret void
}

; The way out of both loops runs once, not once for each entry of the inner one.
; CHECK-LABEL: define void @rare_after_nest(
; CHECK:         call void @medium(i32 7)
define void @rare_after_nest(i32 %0) {
  br label %outer
outer:
  call void @g()
  br label %inner
inner:
  switch i32 %0, label %inner [ i32 7, label %latch i32 9, label %out ]
latch:
  br label %outer
out:
  switch i32 %0, label %rare [
    i32 0, label %done i32 1, label %done i32 2, label %done i32 3, label %done i32 4, label %done i32 5, label %done i32 6, label %done i32 7, label %done i32 8, label %done i32 9, label %done i32 10, label %done i32 11, label %done i32 12, label %done i32 13, label %done i32 14, label %done i32 15, label %done i32 16, label %done i32 17, label %done i32 18, label %done i32 19, label %done i32 20, label %done i32 21, label %done i32 22, label %done i32 23, label %done i32 24, label %done i32 25, label %done i32 26, label %done i32 27, label %done i32 28, label %done i32 29, label %done i32 30, label %done i32 31, label %done i32 32, label %done i32 33, label %done i32 34, label %done i32 35, label %done i32 36, label %done i32 37, label %done i32 38, label %done i32 39, label %done i32 40, label %done i32 41, label %done i32 42, label %done i32 43, label %done i32 44, label %done i32 45, label %done i32 46, label %done i32 47, label %done i32 48, label %done i32 49, label %done i32 50, label %done i32 51, label %done i32 52, label %done i32 53, label %done i32 54, label %done i32 55, label %done i32 56, label %done i32 57, label %done i32 58, label %done i32 59, label %done
  ]
rare:
  call void @medium(i32 7)
  br label %done
done:
  ret void
}

; The first call runs once in 101 times, the second once in 11 times.
; CHECK-LABEL: define void @rare_branch(
; CHECK:         call void @medium(i32 1)
; CHECK:         call void @use_int(i32 2)
define void @rare_branch(i1 %0, i1 %1) {
  br i1 %0, label %a, label %b, !prof !28
a:
  call void @medium(i32 1)
  br label %b
b:
  br i1 %1, label %d, label %c, !prof !29
c:
  call void @medium(i32 2)
  br label %d
d:
  ret void
}

define void @cold_function() cold {
  call void @medium(i32 6)
  call void @medium(i32 6)
  call void @medium(i32 6)
  ret void
}
define void @medium(i32 %x) {
  call void @use_int(i32 %x)
  call void @use_int(i32 %x)
  call void @use_int(i32 %x)
  ret void
}

; The last call of a function that goes with it is always worth it.
; CHECK-LABEL: define void @sole(
; CHECK-NEXT:    call void (...) @w(
; CHECK-NEXT:    ret void
; CHECK-LABEL: define void @not_sole(
; CHECK-NEXT:    call void @called_twice()
; CHECK-NEXT:    call void @called_twice()
; CHECK-NEXT:    call void @called_elsewhere()
; CHECK-NEXT:    call void (...) @w(
; CHECK-NEXT:    ret void
define void @sole() {
  call void @called_once()
  ret void
}
define void @not_sole() {
  call void @called_twice()
  call void @called_twice()
  call void @called_elsewhere()
  call void @called_here()
  ret void
}
; CHECK: define internal void @called_twice(
define internal void @called_twice() {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}
define linkonce_odr void @called_elsewhere() {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}
define linkonce_odr void @called_here() likely_module_local {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}
define internal void @called_once() {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}

; The accesses to a slot go away, unless its address is used otherwise.
; CHECK-LABEL: define void @slots(
; CHECK:         call void @accesses(ptr %0)
; CHECK-NOT:     call void @accesses(
; CHECK:         call void @keeps(ptr
; CHECK:       }
define void @slots(ptr %0) {
  %s = alloca [4 x i32]
  %s1 = getelementptr i8, ptr %s, i64 4
  call void @accesses(ptr %0)
  call void @accesses(ptr %s1)
  call void @keeps(ptr %s)
  ret void
}
define void @accesses(ptr %p) {
  %q = getelementptr i8, ptr %p, i64 4
  %v = load i32, ptr %q
  store i32 %v, ptr %p
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}
define void @keeps(ptr %p) {
  %q = getelementptr i8, ptr %p, i64 4
  %v = load i32, ptr %q
  store ptr %p, ptr %q
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}

; What the constant decides: 1 takes the short way, 2 the long one.
; CHECK-LABEL: define void @constants(
; CHECK-NEXT:    call void @by_flag(i32 %0, ptr %1)
; CHECK:         call void @by_flag(i32 2, ptr %1)
; CHECK:         call void @g()
; CHECK:       }
define void @constants(i32 %0, ptr %1) {
  call void @by_flag(i32 %0, ptr %1)
  call void @by_flag(i32 1, ptr @g)
  call void @by_flag(i32 2, ptr %1)
  ret void
}
define void @by_flag(i32 %n, ptr %f) {
  %m = mul i32 %n, 3
  %c = icmp eq i32 %m, 3
  br i1 %c, label %short, label %long
short:
  call void %f()
  ret void
long:
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}

; A call that comes with a copy is seen again: @by_flag(1) is not small, but
; worth it where @flag_1 is not called rarely.
; CHECK-LABEL: define void @flags(
; CHECK:         call void @by_other_flag(i32 1)
; CHECK:         call void @use_int(i32 9)
; CHECK:       }
define void @flags(i1 %0) {
  br i1 %0, label %a, label %b
a:
  call void @pass_flag(i32 1)
  unreachable
b:
  call void @pass_flag(i32 1)
  ret void
}
define void @pass_flag(i32 %n) {
  call void @by_other_flag(i32 %n)
  ret void
}
define void @by_other_flag(i32 %n) {
  %c = icmp eq i32 %n, 1
  br i1 %c, label %short, label %long
short:
  call void @use_int(i32 9)
  call void @use_int(i32 9)
  call void @use_int(i32 9)
  ret void
long:
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}

; Not only cheap functions.
; CHECK-LABEL: define void @always(
; CHECK-NOT:     @always_
; CHECK:       }
define void @always() {
  call void @always_function()
  call void @always_call() alwaysinline
  ret void
}
define void @always_function() alwaysinline "target-features"="+avx2" {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}
define void @always_call() {
  call void (...) @w(i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0)
  ret void
}

; --- Locations ---

; The two copies of @inner have different calls around them.
; CHECK-LABEL: define void @outer(
; CHECK-NEXT:    call void @use_int(i32 1), !dbg [[L1:![0-9]+]]
; CHECK-NEXT:    call void @g(), !dbg [[M1:![0-9]+]]
; CHECK-NEXT:    call void @use_int(i32 1), !dbg [[L2:![0-9]+]]
; CHECK-NEXT:    call void @g(), !dbg [[M2:![0-9]+]]
define void @outer() !dbg !5 {
  call void @middle(), !dbg !12
  call void @middle(), !dbg !13
  ret void, !dbg !13
}
define void @middle() !dbg !6 {
  call void @inner(i32 1), !dbg !11
  call void @g(), !dbg !14
  ret void, !dbg !14
}
define void @inner(i32 %x) !dbg !7 {
  call void @use_int(i32 %x), !dbg !10
  ret void, !dbg !10
}

; The branch skips one entry of an irreducible loop, but the other one leads there.
; CHECK-LABEL: define void @irreducible_loop(
; CHECK:         [[X:%.*]] = phi i32 [ [[Y:%.*]], %{{.*}} ], [ 1, %0 ]
; CHECK-NEXT:    call void @use_int(i32 [[X]])
; CHECK-NEXT:    [[Z:%.*]] = add i32 [[X]], 1
; CHECK:         [[Y]] = phi i32 [ 1, %0 ], [ [[Z]], %{{.*}} ]
; CHECK-NEXT:    call void @use_int(i32 [[Y]])
; CHECK-NEXT:    icmp slt i32 [[Y]], 9
define void @irreducible_loop() {
  call void @two_entries(i32 1)
  ret void
}
define internal void @two_entries(i32 %n) {
  %c = icmp eq i32 %n, 0
  br i1 %c, label %a, label %b
a:
  %x = phi i32 [ %y, %b ], [ %n, %0 ]
  call void @use_int(i32 %x)
  %z = add i32 %x, 1
  br label %b
b:
  %y = phi i32 [ %n, %0 ], [ %z, %a ]
  call void @use_int(i32 %y)
  %d = icmp slt i32 %y, 9
  br i1 %d, label %a, label %exit
exit:
  ret void
}

; Without a location of the call there is none in the copy.
; CHECK-LABEL: define void @no_location(
; CHECK-NEXT:    call void @use_int(i32 1){{$}}
define void @no_location() {
  call void @inner(i32 1)
  ret void
}

; The locations in !llvm.loop are those of the copy.
; CHECK-LABEL: define void @loop_caller(
; CHECK:         br i1 {{.*}}, !dbg [[B:![0-9]+]], !llvm.loop [[LOOP:![0-9]+]]
define internal void @loop() !dbg !20 {
  br label %l
l:
  %i = phi i32 [ 0, %0 ], [ %j, %l ]
  call void @use_int(i32 %i)
  %j = add i32 %i, 1
  %c = icmp slt i32 %j, 1000
  br i1 %c, label %l, label %exit, !dbg !22, !llvm.loop !15
exit:
  ret void
}
define void @loop_caller() !dbg !21 {
  call void @loop(), !dbg !23
  ret void
}

; With optsize or minsize, the caller only takes a callee of this size if it is inline.
; CHECK-LABEL: define i32 @calls_sized(
; CHECK-NOT:     call
; CHECK-LABEL: define i32 @small_calls_sized(
; CHECK:         call i32 @sized(
; CHECK-NOT:     call
; CHECK:         ret i32
; CHECK-LABEL: define i32 @smaller_calls_sized(
; CHECK:         call i32 @sized(
; CHECK:         ret i32
define i32 @sized(i32 %v0) {
  %v1 = xor i32 %v0, 3
  %v2 = mul i32 %v1, 4
  %v3 = xor i32 %v2, 5
  %v4 = mul i32 %v3, 6
  %v5 = xor i32 %v4, 7
  %v6 = mul i32 %v5, 8
  %v7 = xor i32 %v6, 9
  %v8 = mul i32 %v7, 10
  %v9 = xor i32 %v8, 11
  %v10 = mul i32 %v9, 12
  %v11 = xor i32 %v10, 13
  %v12 = mul i32 %v11, 14
  %v13 = xor i32 %v12, 15
  %v14 = mul i32 %v13, 16
  %v15 = xor i32 %v14, 17
  %v16 = mul i32 %v15, 18
  %v17 = xor i32 %v16, 19
  %v18 = mul i32 %v17, 20
  %v19 = xor i32 %v18, 21
  %v20 = mul i32 %v19, 22
  %v21 = xor i32 %v20, 23
  %v22 = mul i32 %v21, 24
  %v23 = xor i32 %v22, 25
  %v24 = mul i32 %v23, 26
  %v25 = xor i32 %v24, 27
  %v26 = mul i32 %v25, 28
  %v27 = xor i32 %v26, 29
  %v28 = mul i32 %v27, 30
  %v29 = xor i32 %v28, 31
  %v30 = mul i32 %v29, 32
  ret i32 %v30
}
define i32 @sized_inline(i32 %v0) inlinehint {
  %v1 = xor i32 %v0, 3
  %v2 = mul i32 %v1, 4
  %v3 = xor i32 %v2, 5
  %v4 = mul i32 %v3, 6
  %v5 = xor i32 %v4, 7
  %v6 = mul i32 %v5, 8
  %v7 = xor i32 %v6, 9
  %v8 = mul i32 %v7, 10
  %v9 = xor i32 %v8, 11
  %v10 = mul i32 %v9, 12
  %v11 = xor i32 %v10, 13
  %v12 = mul i32 %v11, 14
  %v13 = xor i32 %v12, 15
  %v14 = mul i32 %v13, 16
  %v15 = xor i32 %v14, 17
  %v16 = mul i32 %v15, 18
  %v17 = xor i32 %v16, 19
  %v18 = mul i32 %v17, 20
  %v19 = xor i32 %v18, 21
  %v20 = mul i32 %v19, 22
  %v21 = xor i32 %v20, 23
  %v22 = mul i32 %v21, 24
  %v23 = xor i32 %v22, 25
  %v24 = mul i32 %v23, 26
  %v25 = xor i32 %v24, 27
  %v26 = mul i32 %v25, 28
  %v27 = xor i32 %v26, 29
  %v28 = mul i32 %v27, 30
  %v29 = xor i32 %v28, 31
  %v30 = mul i32 %v29, 32
  ret i32 %v30
}
define i32 @calls_sized(i32 %0) {
  %a = call i32 @sized(i32 %0)
  ret i32 %a
}
define i32 @small_calls_sized(i32 %0) optsize {
  %a = call i32 @sized(i32 %0)
  %b = call i32 @sized_inline(i32 %a)
  ret i32 %b
}
define i32 @smaller_calls_sized(i32 %0) minsize {
  %a = call i32 @sized(i32 %0)
  ret i32 %a
}

; A parameter is called that is a function after inlining, here through two calls.
; CHECK-LABEL: define i32 @passes_function(
; CHECK-NOT:     call
; CHECK:         ret i32
define i32 @passes_function(ptr %p, ptr %q) {
  %r = call i32 @pass_on(ptr @compare, ptr %p, ptr %q)
  ret i32 %r
}
define internal i32 @pass_on(ptr %f, ptr %p, ptr %q) {
  %r = call i32 @call_twice(ptr %q, ptr %p, ptr %f)
  ret i32 %r
}
define internal i32 @call_twice(ptr %p, ptr %q, ptr %f) {
  %a = call i32 %f(ptr %p, ptr %q)
  %b = call i32 %f(ptr %q, ptr %p)
  %r = xor i32 %a, %b
  ret i32 %r
}
define internal i32 @compare(ptr %p, ptr %q) {
  %a = load i32, ptr %p
  %b = load i32, ptr %q
  %r = sub i32 %a, %b
  ret i32 %r
}

; @unfinished comes after @passes_unfinished, which it calls. The type of @other_type is not that of the call.
; CHECK-LABEL: define void @unfinished(
; CHECK-LABEL: define void @passes_unfinished(
; CHECK-NEXT:    call void @unfinished(ptr %0)
; CHECK-NEXT:    call void @other_type(ptr %0)
; CHECK-NEXT:    ret void
define void @unfinished(ptr %p) {
  call void @use(ptr %p)
  call void @passes_unfinished(ptr %p)
  ret void
}
define void @passes_unfinished(ptr %p) noinline {
  call void @call_with(ptr @unfinished, ptr %p)
  call void @call_with(ptr @other_type, ptr %p)
  ret void
}
define internal void @call_with(ptr %f, ptr %p) {
  call void %f(ptr %p)
  ret void
}
define void @other_type(i64 %x) {
  ret void
}

; @call_medium is only inlined where the function is known, so two levels at once.
; CHECK-LABEL: define i32 @passes_through(
; CHECK-NOT:     call
; CHECK:         ret i32
; CHECK-LABEL: define i32 @pass_through(
; CHECK:         call i32 @call_medium(
define i32 @passes_through(i32 %x) {
  %r = call i32 @pass_through(ptr @increment, i32 %x)
  ret i32 %r
}
define i32 @pass_through(ptr %f, i32 %x) {
  %r = call i32 @call_medium(i32 %x, ptr %f)
  ret i32 %r
}
define i32 @call_medium(i32 %x, ptr %f) {
  %v0 = call i32 %f(i32 %x)
  %v1 = xor i32 %v0, 3
  %v2 = mul i32 %v1, 4
  %v3 = xor i32 %v2, 5
  %v4 = mul i32 %v3, 6
  %v5 = xor i32 %v4, 7
  %v6 = mul i32 %v5, 8
  %v7 = xor i32 %v6, 9
  %v8 = mul i32 %v7, 10
  %v9 = xor i32 %v8, 11
  %v10 = mul i32 %v9, 12
  %v11 = xor i32 %v10, 13
  %v12 = mul i32 %v11, 14
  %v13 = xor i32 %v12, 15
  %v14 = mul i32 %v13, 16
  %v15 = xor i32 %v14, 17
  %v16 = mul i32 %v15, 18
  %v17 = xor i32 %v16, 19
  %v18 = mul i32 %v17, 20
  %v19 = xor i32 %v18, 21
  %v20 = mul i32 %v19, 22
  %v21 = xor i32 %v20, 23
  %v22 = mul i32 %v21, 24
  %v23 = xor i32 %v22, 25
  %v24 = mul i32 %v23, 26
  %v25 = xor i32 %v24, 27
  %v26 = mul i32 %v25, 28
  %v27 = xor i32 %v26, 29
  %v28 = mul i32 %v27, 30
  %v29 = xor i32 %v28, 31
  %v30 = mul i32 %v29, 32
  %v31 = xor i32 %v30, 33
  %v32 = mul i32 %v31, 34
  %v33 = xor i32 %v32, 35
  %v34 = mul i32 %v33, 36
  %v35 = xor i32 %v34, 37
  %v36 = mul i32 %v35, 38
  %v37 = xor i32 %v36, 39
  %v38 = mul i32 %v37, 40
  %v39 = xor i32 %v38, 41
  %v40 = mul i32 %v39, 42
  %v41 = xor i32 %v40, 43
  %v42 = mul i32 %v41, 44
  %v43 = xor i32 %v42, 45
  %v44 = mul i32 %v43, 46
  %v45 = xor i32 %v44, 47
  %v46 = mul i32 %v45, 48
  %v47 = xor i32 %v46, 49
  %v48 = mul i32 %v47, 50
  %v49 = xor i32 %v48, 51
  %v50 = mul i32 %v49, 52
  %v51 = xor i32 %v50, 53
  %v52 = mul i32 %v51, 54
  %v53 = xor i32 %v52, 55
  %v54 = mul i32 %v53, 56
  %v55 = xor i32 %v54, 57
  %v56 = mul i32 %v55, 58
  %v57 = xor i32 %v56, 59
  %v58 = mul i32 %v57, 60
  %v59 = xor i32 %v58, 61
  %v60 = mul i32 %v59, 62
  %v61 = xor i32 %v60, 63
  %v62 = mul i32 %v61, 64
  %v63 = xor i32 %v62, 65
  %v64 = mul i32 %v63, 66
  %v65 = xor i32 %v64, 67
  %v66 = mul i32 %v65, 68
  %v67 = xor i32 %v66, 69
  %v68 = mul i32 %v67, 70
  %v69 = xor i32 %v68, 71
  %v70 = mul i32 %v69, 72
  %v71 = xor i32 %v70, 73
  %v72 = mul i32 %v71, 74
  %v73 = xor i32 %v72, 75
  %v74 = mul i32 %v73, 76
  %v75 = xor i32 %v74, 77
  %v76 = mul i32 %v75, 78
  %v77 = xor i32 %v76, 79
  %v78 = mul i32 %v77, 80
  %v79 = xor i32 %v78, 81
  %v80 = mul i32 %v79, 82
  %v81 = xor i32 %v80, 83
  %v82 = mul i32 %v81, 84
  %v83 = xor i32 %v82, 85
  %v84 = mul i32 %v83, 86
  ret i32 %v84
}
define i32 @increment(i32 %x) {
  %r = add i32 %x, 1
  ret i32 %r
}

; The bonus for the last call does not count, also for the only direct call.
; CHECK-LABEL: define i32 @passes_large(
; CHECK:         call i32 @large_twice(
; CHECK:         call i32 @large_twice(
; CHECK:         call i32 @large_twice(
define i32 @passes_large(i32 %x) {
  %r = call i32 @call_twice_value(ptr @large_twice, i32 %x)
  %s = call i32 @large_twice(i32 %r)
  ret i32 %s
}
define internal i32 @call_twice_value(ptr %f, i32 %x) {
  %a = call i32 %f(i32 %x)
  %b = call i32 %f(i32 %a)
  ret i32 %b
}
; CHECK: define internal i32 @large_twice(
define internal i32 @large_twice(i32 %v0) {
  %v1 = xor i32 %v0, 3
  %v2 = mul i32 %v1, 4
  %v3 = xor i32 %v2, 5
  %v4 = mul i32 %v3, 6
  %v5 = xor i32 %v4, 7
  %v6 = mul i32 %v5, 8
  %v7 = xor i32 %v6, 9
  %v8 = mul i32 %v7, 10
  %v9 = xor i32 %v8, 11
  %v10 = mul i32 %v9, 12
  %v11 = xor i32 %v10, 13
  %v12 = mul i32 %v11, 14
  %v13 = xor i32 %v12, 15
  %v14 = mul i32 %v13, 16
  %v15 = xor i32 %v14, 17
  %v16 = mul i32 %v15, 18
  %v17 = xor i32 %v16, 19
  %v18 = mul i32 %v17, 20
  %v19 = xor i32 %v18, 21
  %v20 = mul i32 %v19, 22
  %v21 = xor i32 %v20, 23
  %v22 = mul i32 %v21, 24
  %v23 = xor i32 %v22, 25
  %v24 = mul i32 %v23, 26
  %v25 = xor i32 %v24, 27
  %v26 = mul i32 %v25, 28
  %v27 = xor i32 %v26, 29
  %v28 = mul i32 %v27, 30
  %v29 = xor i32 %v28, 31
  %v30 = mul i32 %v29, 32
  %v31 = xor i32 %v30, 33
  %v32 = mul i32 %v31, 34
  %v33 = xor i32 %v32, 35
  %v34 = mul i32 %v33, 36
  %v35 = xor i32 %v34, 37
  %v36 = mul i32 %v35, 38
  %v37 = xor i32 %v36, 39
  %v38 = mul i32 %v37, 40
  %v39 = xor i32 %v38, 41
  %v40 = mul i32 %v39, 42
  %v41 = xor i32 %v40, 43
  %v42 = mul i32 %v41, 44
  %v43 = xor i32 %v42, 45
  %v44 = mul i32 %v43, 46
  %v45 = xor i32 %v44, 47
  %v46 = mul i32 %v45, 48
  %v47 = xor i32 %v46, 49
  %v48 = mul i32 %v47, 50
  %v49 = xor i32 %v48, 51
  %v50 = mul i32 %v49, 52
  %v51 = xor i32 %v50, 53
  %v52 = mul i32 %v51, 54
  %v53 = xor i32 %v52, 55
  %v54 = mul i32 %v53, 56
  %v55 = xor i32 %v54, 57
  %v56 = mul i32 %v55, 58
  %v57 = xor i32 %v56, 59
  %v58 = mul i32 %v57, 60
  %v59 = xor i32 %v58, 61
  %v60 = mul i32 %v59, 62
  %v61 = xor i32 %v60, 63
  %v62 = mul i32 %v61, 64
  %v63 = xor i32 %v62, 65
  %v64 = mul i32 %v63, 66
  %v65 = xor i32 %v64, 67
  %v66 = mul i32 %v65, 68
  %v67 = xor i32 %v66, 69
  %v68 = mul i32 %v67, 70
  %v69 = xor i32 %v68, 71
  %v70 = mul i32 %v69, 72
  %v71 = xor i32 %v70, 73
  %v72 = mul i32 %v71, 74
  %v73 = xor i32 %v72, 75
  %v74 = mul i32 %v73, 76
  %v75 = xor i32 %v74, 77
  %v76 = mul i32 %v75, 78
  %v77 = xor i32 %v76, 79
  %v78 = mul i32 %v77, 80
  %v79 = xor i32 %v78, 81
  %v80 = mul i32 %v79, 82
  %v81 = xor i32 %v80, 83
  %v82 = mul i32 %v81, 84
  %v83 = xor i32 %v82, 85
  %v84 = mul i32 %v83, 86
  %v85 = xor i32 %v84, 87
  %v86 = mul i32 %v85, 88
  %v87 = xor i32 %v86, 89
  %v88 = mul i32 %v87, 90
  %v89 = xor i32 %v88, 91
  %v90 = mul i32 %v89, 92
  ret i32 %v90
}

; A switch costs more without jump tables.
; CHECK-LABEL: define i32 @calls_switch(
; CHECK-NEXT:    call i32 @large_switch(
; CHECK-NEXT:    switch i32 %0,
define i32 @calls_switch(i32 %x) {
  %a = call i32 @large_switch(i32 %x)
  %b = call i32 @switch_with_table(i32 %x)
  %r = add i32 %a, %b
  ret i32 %r
}
define i32 @switch_with_table(i32 %x) {
  switch i32 %x, label %d [ i32 0, label %c0 i32 1, label %c1 i32 2, label %c2 i32 3, label %c3 i32 4, label %c4 i32 5, label %c0 i32 6, label %c1 i32 7, label %c2 i32 8, label %c3 i32 9, label %c4 i32 10, label %c0 i32 11, label %c1 i32 12, label %c2 i32 13, label %c3 i32 14, label %c4 i32 15, label %c0 i32 16, label %c1 i32 17, label %c2 i32 18, label %c3 i32 19, label %c4 i32 20, label %c0 i32 21, label %c1 i32 22, label %c2 i32 23, label %c3 i32 24, label %c4 i32 25, label %c0 i32 26, label %c1 i32 27, label %c2 i32 28, label %c3 i32 29, label %c4 i32 30, label %c0 i32 31, label %c1 i32 32, label %c2 i32 33, label %c3 i32 34, label %c4 i32 35, label %c0 ]
c0:
  ret i32 7
c1:
  ret i32 11
c2:
  ret i32 5
c3:
  ret i32 2
c4:
  ret i32 9
d:
  ret i32 0
}
define i32 @large_switch(i32 %x) "no-jump-tables"="true" {
  switch i32 %x, label %d [ i32 0, label %c0 i32 1, label %c1 i32 2, label %c2 i32 3, label %c3 i32 4, label %c4 i32 5, label %c0 i32 6, label %c1 i32 7, label %c2 i32 8, label %c3 i32 9, label %c4 i32 10, label %c0 i32 11, label %c1 i32 12, label %c2 i32 13, label %c3 i32 14, label %c4 i32 15, label %c0 i32 16, label %c1 i32 17, label %c2 i32 18, label %c3 i32 19, label %c4 i32 20, label %c0 i32 21, label %c1 i32 22, label %c2 i32 23, label %c3 i32 24, label %c4 i32 25, label %c0 i32 26, label %c1 i32 27, label %c2 i32 28, label %c3 i32 29, label %c4 i32 30, label %c0 i32 31, label %c1 i32 32, label %c2 i32 33, label %c3 i32 34, label %c4 i32 35, label %c0 ]
c0:
  ret i32 7
c1:
  ret i32 11
c2:
  ret i32 5
c3:
  ret i32 2
c4:
  ret i32 9
d:
  ret i32 0
}

; The phi becomes @unpassed when its function is inlined. No call passes @unpassed, so it may not be finished.
; CHECK-LABEL: define i32 @unpassed(
; CHECK-LABEL: define i32 @selects_function(
; CHECK:         call i32 @unpassed(
; CHECK-LABEL: define i32 @select_function(
define i32 @unpassed(i32 %x) {
  ret i32 %x
}
define i32 @selects_function(i32 %x) {
  %r = call i32 @select_function(i32 %x, i1 true)
  ret i32 %r
}
define i32 @select_function(i32 %x, i1 %c) {
  br i1 %c, label %a, label %b
a:
  br label %b
b:
  %f = phi ptr [ undef, %0 ], [ @unpassed, %a ]
  %r = call i32 @call_medium(i32 %x, ptr %f)
  ret i32 %r
}

; A cast costs nothing, but SROA needs the constant.
define internal void @fill_byte(ptr %0, i32 %1) {
  %c = trunc i32 %1 to i8
  call void @llvm.memset.p0.i64(ptr %0, i8 %c, i64 20, i1 false)
  ret void
}
; CHECK-LABEL: @fills_byte(
; CHECK-NEXT:    call void @llvm.memset.p0.i64(ptr %0, i8 1, i64 20, i1 false)
; CHECK-NEXT:    ret void
define void @fills_byte(ptr %0) {
  call void @fill_byte(ptr %0, i32 257)
  ret void
}
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)

; CHECK: attributes #[[#NULL]] = { null_pointer_is_valid }
; CHECK-DAG:   [[B]] = !DILocation(line: 12, scope: !{{[0-9]+}}, inlinedAt: [[AT:![0-9]+]])
; CHECK-DAG:   [[LOOP]] = distinct !{[[LOOP]], [[S:![0-9]+]], [[E:![0-9]+]], [[P:![0-9]+]]}
; CHECK-DAG:   [[S]] = !DILocation(line: 8, scope: !{{[0-9]+}}, inlinedAt: [[AT]])
; CHECK-DAG:   [[AT]] = distinct !DILocation(line: 11, scope: !{{[0-9]+}})
; CHECK-DAG:   [[E]] = !DILocation(line: 9, scope: !{{[0-9]+}}, inlinedAt: [[AT]])
; CHECK-DAG:   [[P]] = !{!"llvm.loop.mustprogress"}
; CHECK-DAG:   [[L1]] = !DILocation(line: 1, scope: !{{.*}}, inlinedAt: [[I1:![0-9]+]])
; CHECK-DAG:   [[I1]] = distinct !DILocation(line: 2, scope: !{{.*}}, inlinedAt: [[O1:![0-9]+]])
; CHECK-DAG:   [[M1]] = !DILocation(line: 3, scope: !{{.*}}, inlinedAt: [[O1]])
; CHECK-DAG:   [[O1]] = distinct !DILocation(line: 4, scope: !{{[0-9]+}})
; CHECK-DAG:   [[L2]] = !DILocation(line: 1, scope: !{{.*}}, inlinedAt: [[I2:![0-9]+]])
; CHECK-DAG:   [[I2]] = distinct !DILocation(line: 2, scope: !{{.*}}, inlinedAt: [[O2:![0-9]+]])
; CHECK-DAG:   [[M2]] = !DILocation(line: 3, scope: !{{.*}}, inlinedAt: [[O2]])
; CHECK-DAG:   [[O2]] = distinct !DILocation(line: 5, scope: !{{[0-9]+}})

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C, file: !1, emissionKind: LineTablesOnly)
!1 = !DIFile(filename: "a.c", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DISubroutineType(types: !{})
!5 = distinct !DISubprogram(name: "outer", file: !1, line: 4, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!6 = distinct !DISubprogram(name: "middle", file: !1, line: 2, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!7 = distinct !DISubprogram(name: "inner", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!10 = !DILocation(line: 1, scope: !7)
!11 = !DILocation(line: 2, scope: !6)
!12 = !DILocation(line: 4, scope: !5)
!13 = !DILocation(line: 5, scope: !5)
!14 = !DILocation(line: 3, scope: !6)
!15 = distinct !{!15, !16, !17, !18}
!16 = !DILocation(line: 8, scope: !20)
!17 = !DILocation(line: 9, scope: !20)
!18 = !{!"llvm.loop.mustprogress"}
!20 = distinct !DISubprogram(name: "loop", file: !1, line: 7, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!21 = distinct !DISubprogram(name: "loop_caller", file: !1, line: 10, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!22 = !DILocation(line: 12, scope: !20)
!23 = !DILocation(line: 11, scope: !21)
!24 = !{!25}
!25 = distinct !{!25, !26}
!26 = distinct !{!26, i1 false}
!27 = !{i32 1}
!28 = !{!"branch_weights", i32 1, i32 100}
!29 = !{!"branch_weights", i32 10, i32 1}
