; RUN: miniopt -verify -passes=gvn -S %s -o - | FileCheck %s

target datalayout = "e-i64:64-n8:16:32:64"

declare noalias ptr @malloc(i64) memory(inaccessiblemem: readwrite)
declare void @use(i32)
declare void @use1(i1)
declare void @clobber()
declare void @keep(ptr)
declare void @llvm.lifetime.start.p0(ptr)
declare void @llvm.lifetime.end.p0(ptr)
declare void @reads(ptr) memory(read)
declare void @borrow(ptr captures(none))
declare i32 @pure(i32) nounwind willreturn memory(none)

; Equal operations, also with exchanged operands; common flags remain.
; CHECK-LABEL: @equal
; CHECK-NEXT:  %3 = add nsw i32 %0, %1
; CHECK-NEXT:  %4 = mul i32 %3, %3
; CHECK-NEXT:  %5 = call i32 @pure(i32 %4)
; CHECK-NEXT:  %6 = xor i32 %5, %4
; CHECK-NEXT:  ret i32 %6
define i32 @equal(i32 %0, i32 %1) {
  %a = add nuw nsw i32 %0, %1
  %b = add nsw i32 %1, %0
  %c = mul i32 %a, %b
  %d = call i32 @pure(i32 %c)
  %e = call i32 @pure(i32 %c)
  %x = sub i32 %d, %e
  %y = or i32 %x, %c
  %f = xor i32 %e, %y
  ret i32 %f
}

; Only %d dominates another block, %e. The walk visits %a, %b, %c, %d, %e; the
; entry reaches %c around %a and %b.
; CHECK-LABEL: @dominators
; CHECK-COUNT-3: add i32 %1, 1
; CHECK:         %[[#D:]] = add i32 %1, 1
; CHECK-NEXT:    call void @use(i32 %[[#D]])
; CHECK-NEXT:    br
; CHECK:         call void @use(i32 %[[#D]])
; CHECK-NEXT:    br
define void @dominators(i1 %0, i32 %1) {
  br i1 %0, label %a, label %d
a:
  %t = add i32 %1, 1
  call void @use(i32 %t)
  br i1 %0, label %b, label %c
b:
  %u = add i32 %1, 1
  call void @use(i32 %u)
  br i1 %0, label %c, label %b
c:
  %v = add i32 %1, 1
  call void @use(i32 %v)
  ret void
d:
  %w = add i32 %1, 1
  call void @use(i32 %w)
  br label %e
e:
  %x = add i32 %1, 1
  call void @use(i32 %x)
  br label %b
}

; Neither branch dominates the other.
; CHECK-LABEL: @siblings
; CHECK-COUNT-2: add i32 %1, 1
define i32 @siblings(i1 %0, i32 %1) {
  br i1 %0, label %a, label %b
a:
  %x = add i32 %1, 1
  ret i32 %x
b:
  %y = add i32 %1, 1
  ret i32 %y
}

; A store to another field, to a new object, and a call that only reads.
; CHECK-LABEL: @loads
; CHECK:       [[V:%.*]] = load i32, ptr %0
; CHECK-NOT:   load
; CHECK:       ret i32 [[V]]
define i32 @loads(ptr %0) {
  %v = load i32, ptr %0
  %p = getelementptr i8, ptr %0, i64 4
  store i32 1, ptr %p
  %m = call ptr @malloc(i64 4)
  store i32 2, ptr %m
  call void @reads(ptr %m)
  %w = load i32, ptr %0
  %x = load i32, ptr %p
  %y = sub i32 %w, %v
  %z = add i32 %y, %x
  %t = sub i32 %z, 1
  %r = add i32 %t, %v
  ret i32 %r
}

; CHECK-LABEL: @may_alias
; CHECK:       load i32, ptr %0
; CHECK:       load i32, ptr %0
define i32 @may_alias(ptr %0, ptr %1) {
  %v = load i32, ptr %0
  store i32 1, ptr %1
  %w = load i32, ptr %0
  %x = add i32 %v, %w
  ret i32 %x
}

; Only %0 is noalias. %1 may point to @word.
; CHECK-LABEL: @noalias(
; CHECK:         %[[V:.*]] = load i32, ptr %1
; CHECK-NEXT:    store i32 1, ptr %0
; CHECK-NEXT:    store i32 2, ptr %1
; CHECK-NEXT:    %[[W:.*]] = load i32, ptr @word
; CHECK-NEXT:    store i32 3, ptr %1
; CHECK-NEXT:    %[[X:.*]] = load i32, ptr @word
; CHECK-NEXT:    call void @four(i32 %[[V]], i32 1, i32 %[[W]], i32 %[[X]])
define void @noalias(ptr noalias %0, ptr %1) {
  %u = load i32, ptr %1
  store i32 1, ptr %0
  %v = load i32, ptr %1
  store i32 2, ptr %1
  %r = load i32, ptr %0
  %w = load i32, ptr @word
  store i32 3, ptr %1
  %x = load i32, ptr @word
  call void @four(i32 %v, i32 %r, i32 %w, i32 %x)
  ret void
}

; The first call cannot know the slot, the second gets its address, and the
; third may have kept it.
; CHECK-LABEL: @captured
; CHECK:       call void @clobber()
; CHECK-NEXT:  call void @borrow(ptr %1)
; CHECK-NEXT:  [[V:%.*]] = load i32, ptr %1
; CHECK-NEXT:  call void @clobber()
; CHECK-NEXT:  ret i32 [[V]]
define i32 @captured() {
  %x = alloca i32
  store i32 1, ptr %x
  call void @clobber()
  %a = load i32, ptr %x
  call void @borrow(ptr %x)
  %b = load i32, ptr %x
  call void @clobber()
  %c = load i32, ptr %x
  %d = mul i32 %a, %c
  ret i32 %d
}

; CHECK-LABEL: @captured_by_call
; CHECK:       call void @clobber()
; CHECK-NEXT:  load i32
define i32 @captured_by_call() {
  %x = alloca i32
  call void @keep(ptr %x)
  store i32 1, ptr %x
  call void @clobber()
  %v = load i32, ptr %x
  ret i32 %v
}

; CHECK-LABEL: @captured_by_store
; CHECK:       call void @clobber()
; CHECK-NEXT:  load i32
define i32 @captured_by_store(ptr %0) {
  %x = alloca [2 x i32]
  %g = getelementptr i8, ptr %x, i64 4
  store ptr %g, ptr %0
  store i32 1, ptr %x
  call void @clobber()
  %v = load i32, ptr %x
  ret i32 %v
}

; A phi in the loop header gives the slot away before its GEP is defined.
; CHECK-LABEL: @captured_by_phi
; CHECK:       call void @clobber()
; CHECK-NEXT:  load i32
define i32 @captured_by_phi(ptr %0, ptr %1, i1 %2) {
  %x = alloca [2 x i32]
  br label %l
l:
  %p = phi ptr [ %0, %3 ], [ %g, %l ]
  store ptr %p, ptr %1
  %g = getelementptr i8, ptr %x, i64 4
  store i32 1, ptr %g
  call void @clobber()
  %v = load i32, ptr %g
  br i1 %2, label %l, label %e
e:
  ret i32 %v
}

; The loop does not write to %0, but it writes to what %p points to later.
; CHECK-LABEL: @loop
; CHECK:       load i32, ptr %0
; CHECK:       phi i64
; CHECK:       load i32, ptr
; CHECK:       store i32 0, ptr
; CHECK-NOT:   load
; CHECK:       ret
define i32 @loop(ptr noalias %0, ptr noalias %1, i1 %2) {
  %a = load i32, ptr %0
  br label %l
l:
  %i = phi i64 [ 0, %3 ], [ %j, %l ]
  %j = add i64 %i, 1
  %p = getelementptr i32, ptr %1, i64 %i
  %v = load i32, ptr %p
  %q = getelementptr i8, ptr %p, i64 4
  store i32 0, ptr %q
  %b = load i32, ptr %0
  %s = add i32 %v, %b
  br i1 %2, label %l, label %e
e:
  %c = load i32, ptr %0
  %r = add i32 %s, %c
  %t = add i32 %r, %a
  ret i32 %t
}

; A store of what is there already; a fact about one load is not kept. What the
; first store writes was maybe there with another type.
; CHECK-LABEL: @stores
; CHECK-NEXT:  %2 = load ptr, ptr %0, align 8{{$}}
; CHECK-NEXT:  store ptr %2, ptr %0, align 8
; CHECK-NEXT:  ret ptr %2
define ptr @stores(ptr %0) {
  %v = load ptr, ptr %0, align 8, !nonnull !0
  %w = load ptr, ptr %0, align 8
  store ptr %w, ptr %0, align 8
  store ptr %w, ptr %0, align 8
  %x = load ptr, ptr %0, align 8
  ret ptr %x
}

; A store of another type in between needs the memory to be written again, also
; if it writes the same bits.
; CHECK-LABEL: @type_changes
; CHECK-NEXT:  store i32 1, ptr %0, align 4, !tbaa [[INT:![0-9]+]]
; CHECK-NEXT:  store float 0.000000e+00, ptr %1, align 4, !tbaa [[FLOAT:![0-9]+]]
; CHECK-NEXT:  store i32 1, ptr %0, align 4, !tbaa [[INT]]
; CHECK-NEXT:  store i32 1, ptr %0, align 4, !tbaa [[FLOAT]]
; CHECK-NEXT:  ret void
define void @type_changes(ptr %0, ptr %1) {
  store i32 1, ptr %0, !tbaa !1
  store float 0.0, ptr %1, !tbaa !3
  store i32 1, ptr %0, !tbaa !1
  store i32 1, ptr %0, !tbaa !3
  store i32 1, ptr %0, !tbaa !3
  ret void
}

; The slot loses its contents at the end of its lifetime.
; CHECK-LABEL: @lifetime
; CHECK-COUNT-2: store i32 1
define void @lifetime() {
  %x = alloca i32
  call void @llvm.lifetime.start.p0(ptr %x)
  store i32 1, ptr %x
  call void @borrow(ptr readonly captures(none) %x) memory(argmem: read)
  call void @llvm.lifetime.end.p0(ptr %x)
  call void @llvm.lifetime.start.p0(ptr %x)
  store i32 1, ptr %x
  call void @borrow(ptr readonly captures(none) %x) memory(argmem: read)
  call void @llvm.lifetime.end.p0(ptr %x)
  ret void
}

; TBAA: int against float; int against the int field of a struct.
; CHECK-LABEL: @tbaa
; CHECK-COUNT-2: load i32, ptr %0
; CHECK-NOT:   load
define i32 @tbaa(ptr %0, ptr %1) {
  %a = load i32, ptr %0, !tbaa !1
  store float 0.0, ptr %1, !tbaa !3
  %b = load i32, ptr %0, !tbaa !1
  store i32 0, ptr %1, !tbaa !7
  %c = load i32, ptr %0, !tbaa !1
  %d = add i32 %a, %b
  %e = add i32 %d, %c
  ret i32 %e
}

; The store writes the upper half of what the load reads. TBAA does not count, as the overlap is known.
; CHECK-LABEL: @overlap
; CHECK-COUNT-2: load i32, ptr %0
define i32 @overlap(ptr %0) {
  %a = load i32, ptr %0, !tbaa !1
  %p = getelementptr i8, ptr %0, i64 2
  store i16 0, ptr %p, !tbaa !3
  %b = load i32, ptr %0, !tbaa !1
  %c = mul i32 %a, %b
  ret i32 %c
}

; One way into each phi writes to %0: the first way, then the second.
; CHECK-LABEL: @merge
; CHECK:         [[A:%.*]] = load i32, ptr %0
; CHECK:         [[B:%.*]] = phi i32 [ 1, {{.*}} ], [ [[A]], {{.*}} ]
; CHECK:         [[C:%.*]] = phi i32 [ [[B]], {{.*}} ], [ 2, {{.*}} ]
; CHECK-NEXT:    mul i32 [[A]], [[B]]
; CHECK-NOT:     load
; CHECK:         ret
define i32 @merge(ptr %0, i1 %1) {
  %a = load i32, ptr %0
  br i1 %1, label %f1, label %t1
t1:
  store i32 1, ptr %0
  br label %m1
f1:
  br label %m1
m1:
  %b = load i32, ptr %0
  br i1 %1, label %f2, label %t2
t2:
  br label %m2
f2:
  store i32 2, ptr %0
  br label %m2
m2:
  %c = load i32, ptr %0
  %d = mul i32 %a, %b
  %e = mul i32 %d, %c
  ret i32 %e
}

; CHECK-LABEL: @other_value
; CHECK-NEXT:  store i32 1, ptr %0
; CHECK-NEXT:  store i32 2, ptr %0
; CHECK-NEXT:  ret i32 2
define i32 @other_value(ptr %0) {
  store i32 1, ptr %0
  store i32 2, ptr %0
  %v = load i32, ptr %0
  ret i32 %v
}

; Equal but for the predicate, or for the index.
; CHECK-LABEL: @differ
; CHECK:       icmp slt
; CHECK:       icmp ult
; CHECK:       extractvalue { i32, i32 } %2, 0
; CHECK:       extractvalue { i32, i32 } %2, 1
define i32 @differ(i32 %0, i32 %1, { i32, i32 } %2) {
  %a = icmp slt i32 %0, %1
  %b = icmp ult i32 %0, %1
  %c = extractvalue { i32, i32 } %2, 0
  %d = extractvalue { i32, i32 } %2, 1
  %e = select i1 %a, i32 %c, i32 %d
  %f = select i1 %b, i32 %e, i32 7
  ret i32 %f
}

; char aliases int; the int of the inner struct is that of the outer one.
; CHECK-LABEL: @tbaa_alias
; CHECK-COUNT-3: load i32, ptr %0
define i32 @tbaa_alias(ptr %0, ptr %1) {
  %a = load i32, ptr %0, !tbaa !9
  store i8 0, ptr %1, !tbaa !11
  %b = load i32, ptr %0, !tbaa !9
  store i32 0, ptr %1, !tbaa !7
  %c = load i32, ptr %0, !tbaa !9
  %d = mul i32 %a, %b
  %e = mul i32 %d, %c
  ret i32 %e
}


; A pointer is not null after an access through it or through an address inside
; of its object, but it may be before one, after one on another way or a volatile
; one, or if the GEP is not inbounds.
; CHECK-LABEL: @not_null
; CHECK:         icmp eq ptr %0, null
; CHECK:         call void @flags(i1 {{%.*}}, i1 false, i1 true, i1 false)
; CHECK:         call void @flags(i1 false, i1 {{%.*}}, i1 {{%.*}}, i1 {{%.*}})
; CHECK:         call void @flags(i1 {{%.*}}, i1 false, i1 false, i1 false)
define void @not_null(ptr %0, ptr %1, ptr %2, ptr %3, ptr %4, i64 %5) {
  %a = icmp eq ptr %0, null
  %x = load i32, ptr %0
  %b = icmp eq ptr %0, null
  %p = getelementptr inbounds i32, ptr %1, i64 %5
  store i32 %x, ptr %p
  %c = icmp ne ptr %1, null
  call void @flags(i1 %a, i1 %b, i1 %c, i1 false)
  br i1 %a, label %then, label %else
then:
  store i32 0, ptr %2
  %d = icmp eq ptr %2, null
  %y = load volatile i32, ptr %3
  %e = icmp eq ptr %3, null
  %q = getelementptr i8, ptr %4, i64 4
  store i32 0, ptr %q
  %f = icmp eq ptr %4, null
  %f2 = icmp eq ptr %0, %1
  call void @flags(i1 %d, i1 %e, i1 %f, i1 %f2)
  br label %else
else:
  %g = icmp eq ptr %2, null
  call void @flags(i1 %g, i1 false, i1 false, i1 false)
  ret void
}
; CHECK-LABEL: @null_is_valid
; CHECK:         icmp eq ptr %0, null
define i1 @null_is_valid(ptr %0) null_pointer_is_valid {
  store i32 0, ptr %0
  %a = icmp eq ptr %0, null
  ret i1 %a
}
; CHECK-LABEL: @other_space
; CHECK:         icmp eq ptr addrspace(257) %0, null
define i1 @other_space(ptr addrspace(257) %0) {
  store i32 0, ptr addrspace(257) %0
  %a = icmp eq ptr addrspace(257) %0, null
  ret i1 %a
}
declare void @flags(i1, i1, i1, i1)

!0 = !{}
!1 = !{!2, !2, i64 0}
!2 = !{!"int", !5, i64 0}
!3 = !{!4, !4, i64 0}
!4 = !{!"float", !5, i64 0}
!5 = !{!"char", !6, i64 0}
!6 = !{!"root"}
!7 = !{!8, !2, i64 4}
!8 = !{!"struct", !4, i64 0, !2, i64 4}
!9 = !{!10, !2, i64 8}
!10 = !{!"outer", !4, i64 0, !8, i64 4}
!11 = !{!5, !5, i64 0}

; What was inserted last at the same place. Not found: a part of what was
; inserted, also if it was inserted itself before, an unknown element.
; CHECK-LABEL: @inserted
; CHECK:       [[U:%.*]] = insertelement <4 x i32> {{.*}}, i32 7, i32 %1
; CHECK-NEXT:  [[E:%.*]] = extractelement <4 x i32> [[U]], i32 0
; CHECK-NEXT:  [[R:%.*]] = insertvalue { i32, { i32, i32 } } poison, i32 9, 1, 0
; CHECK-NEXT:  [[S:%.*]] = insertvalue { i32, { i32, i32 } } [[R]], { i32, i32 } %2, 1
; CHECK-NEXT:  [[P:%.*]] = extractvalue { i32, { i32, i32 } } [[S]], 1, 0
; CHECK-NEXT:  call void @four(i32 %0, i32 [[E]], i32 5, i32 [[P]])
define void @inserted(i32 %0, i32 %1, { i32, i32 } %2) {
  %a = insertelement <4 x i32> poison, i32 %0, i32 0
  %b = insertelement <4 x i32> %a, i32 3, i32 1
  %x = extractelement <4 x i32> %b, i64 0
  %u = insertelement <4 x i32> %b, i32 7, i32 %1
  %e = extractelement <4 x i32> %u, i32 0
  %r = insertvalue { i32, { i32, i32 } } poison, i32 9, 1, 0
  %s = insertvalue { i32, { i32, i32 } } %r, { i32, i32 } %2, 1
  %t = insertvalue { i32, { i32, i32 } } %s, i32 5, 0
  %y = extractvalue { i32, { i32, i32 } } %t, 0
  %p = extractvalue { i32, { i32, i32 } } %s, 1, 0
  call void @four(i32 %x, i32 %e, i32 %y, i32 %p)
  ret void
}
declare void @four(i32, i32, i32, i32)

; %1 + 8 is at least 8 bytes behind the start of its object, so not in @word, but
; may be in the second half of @pair. Without inbounds, %1 may be before @word; a
; noalias argument or %13 need not be the start of an object; @writes may write
; before its argument.
; CHECK-LABEL: @behind
; CHECK:       store i64 1, ptr %
; CHECK-NEXT:  call void @use64(i64 0)
; CHECK:       store i64 2, ptr %
; CHECK-NEXT:  [[A:%.*]] = load i64, ptr getelementptr inbounds
; CHECK-NEXT:  call void @use64(i64 [[A]])
; CHECK:       store i64 3, ptr %
; CHECK-NEXT:  [[B:%.*]] = load i64, ptr @word
; CHECK-NEXT:  call void @use64(i64 [[B]])
; CHECK:       store i64 4, ptr %
; CHECK-NEXT:  [[C:%.*]] = load i64, ptr %1
; CHECK-NEXT:  call void @use64(i64 [[C]])
; CHECK:       call void @writes(
; CHECK-NEXT:  [[F:%.*]] = load i64, ptr @word
; CHECK-NEXT:  call void @use64(i64 [[F]])
; CHECK:       store i64 6, ptr %
; CHECK-NEXT:  [[E:%.*]] = load i64, ptr %
; CHECK-NEXT:  call void @use64(i64 [[E]])
@word = global i64 0
@pair = global [2 x i64] zeroinitializer
define void @behind(ptr %0, ptr noalias %1, i64 %2) {
  %4 = getelementptr inbounds i8, ptr %0, i64 8
  store i64 0, ptr @word
  store i64 1, ptr %4
  %5 = load i64, ptr @word
  call void @use64(i64 %5)
  store i64 0, ptr getelementptr inbounds (i8, ptr @pair, i64 8)
  store i64 2, ptr %4
  %6 = load i64, ptr getelementptr inbounds (i8, ptr @pair, i64 8)
  call void @use64(i64 %6)
  %7 = getelementptr i8, ptr %0, i64 16
  store i64 0, ptr @word
  store i64 3, ptr %7
  %8 = load i64, ptr @word
  call void @use64(i64 %8)
  %9 = getelementptr inbounds i64, ptr %1, i64 %2
  %10 = getelementptr inbounds i8, ptr %9, i64 8
  store i64 0, ptr %1
  store i64 4, ptr %10
  %11 = load i64, ptr %1
  call void @use64(i64 %11)
  store i64 0, ptr @word
  call void @writes(ptr %4)
  %12 = load i64, ptr @word
  call void @use64(i64 %12)
  %13 = getelementptr inbounds i64, ptr @pair, i64 %2
  store i64 0, ptr %13
  store i64 6, ptr %4
  %14 = load i64, ptr %13
  call void @use64(i64 %14)
  ret void
}
declare void @writes(ptr nocapture) nounwind willreturn memory(argmem: write)
declare void @use64(i64)

; Another thread may write before an atomic, but not to %3. The atomics stay.
; CHECK-LABEL: @atomics
; CHECK:       load i32, ptr %0
; CHECK-NEXT:  load atomic i32, ptr %1 acquire
; CHECK-NEXT:  load i32, ptr %0
; CHECK:       fence acquire
; CHECK-NEXT:  load i32, ptr %0
; CHECK-NEXT:  call void @four(i32 {{.*}}, i32 {{.*}}, i32 {{.*}}, i32 7)
; CHECK-NEXT:  store atomic i32 8, ptr [[P:%.*]] monotonic
; CHECK-NEXT:  load i32, ptr [[P]]
; CHECK-NEXT:  load i32, ptr %0
; CHECK-NEXT:  store atomic i32 9, ptr [[P]] monotonic
; CHECK-NEXT:  load i32, ptr %0
; CHECK-NEXT:  load atomic i32, ptr [[Q:%.*]] monotonic
; CHECK-NEXT:  load i32, ptr [[Q]]
define i32 @atomics(ptr %0, ptr %1) {
  %3 = alloca i32
  %x = alloca i32
  store i32 6, ptr %x
  %y = alloca i32
  store i32 5, ptr %y
  store i32 7, ptr %3
  %4 = load i32, ptr %0
  %5 = load atomic i32, ptr %1 acquire, align 4
  %6 = load i32, ptr %0
  fence acquire
  %7 = load i32, ptr %0
  %8 = load i32, ptr %3
  call void @four(i32 %4, i32 %6, i32 %7, i32 %8)
  store atomic i32 8, ptr %x monotonic, align 4
  %9 = load i32, ptr %x
  %10 = load i32, ptr %0
  store atomic i32 9, ptr %x monotonic, align 4
  %11 = load i32, ptr %0
  %12 = load atomic i32, ptr %y monotonic, align 4
  %13 = load i32, ptr %y
  call void @four(i32 %9, i32 %10, i32 %11, i32 %13)
  ret i32 %9
}

; A tested value is the constant where the test holds: in blocks below the edge
; and in the phi that a back edge enters, but not in a phi below both ways.
; CHECK-LABEL: @tested
; CHECK:         [[K:%.*]] = phi i32 [ 0, %{{.*}} ], [ 3, %[[LOOP:.*]] ]
; CHECK:         call void @use(i32 [[K]])
; CHECK:         [[I:%.*]] = call i32 @pure(i32 [[K]])
; CHECK:         call void @use(i32 [[I]])
; CHECK-NEXT:    br i1 {{.*}}, label %[[LOOP]], label %[[OUT:.*]]
; CHECK:       [[OUT]]:
; CHECK-NEXT:    call void @use(i32 [[I]])
; CHECK:         call void @use(i32 5)
; CHECK:         call void @use(i32 6)
; CHECK:         call void @use(i32 %1)
; CHECK:         phi i32 [ %1, {{.*}} ], [ 7, {{.*}} ]
define i32 @tested(i32 %0, i32 %1, i32 %2) {
  br label %loop
loop:
  %k = phi i32 [ 0, %3 ], [ %i, %loop ]
  call void @use(i32 %k)
  %i = call i32 @pure(i32 %k)
  %c = icmp eq i32 %i, 3
  call void @use(i32 %i)
  br i1 %c, label %loop, label %out
out:
  %o = phi i32 [ %i, %loop ]
  call void @use(i32 %o)
  ; Both hold on the first way.
  %d = icmp eq i32 %1, 5
  %e = icmp ne i32 %2, 6
  %f = select i1 %d, i1 %e, i1 false
  br i1 %f, label %both, label %next
both:
  call void @use(i32 %1)
  br label %end
next:
  ; Neither holds on the second.
  %g = select i1 %d, i1 true, i1 %e
  br i1 %g, label %one, label %none
none:
  call void @use(i32 %2)
  br label %end
one:
  call void @use(i32 %1)
  %h = icmp eq i32 %1, 8
  br i1 %h, label %end, label %end
end:
  %p = phi i32 [ 0, %both ], [ 0, %none ], [ 0, %one ], [ 0, %one ]
  %j = icmp eq i32 %1, 9
  br i1 %j, label %merge, label %last
last:
  br label %merge
merge:
  %q = phi i32 [ %1, %end ], [ 7, %last ]
  ret i32 %q
dead:
  call void @use(i32 %1)
  br label %dead
}
; CHECK-LABEL: @both_ways
; CHECK:         phi i32 [ %0, {{.*}} ], [ [[I:%.*]], {{.*}} ], [ [[I]], {{.*}} ]
define void @both_ways(i32 %0) {
  br label %loop
loop:
  %i = phi i32 [ %0, %1 ], [ %j, %loop ], [ %j, %loop ]
  %j = add i32 %i, 1
  call void @use(i32 %j)
  %c = icmp eq i32 %j, 3
  br i1 %c, label %loop, label %loop
}

; operator new writes no memory but errno, which is an int of the C library.
; CHECK-LABEL: @errno(
; CHECK:         [[NEW:%.*]] = call ptr @new
; CHECK-NEXT:    [[A:%.*]] = load i32, ptr %0
; CHECK-NEXT:    [[B:%.*]] = load i32, ptr %1
; CHECK-NEXT:    call void @four(i32 [[A]], i32 [[B]], i32 [[V:%.*]], i32 [[W:%.*]])
; CHECK-NEXT:    call void @four(i32 {{.*}}, i32 {{.*}}, i32 [[V]], i32 [[W]])
; CHECK-NEXT:    call void @use64(i64 0)
define void @errno(ptr %0, ptr %1, ptr %2, ptr %3) {
  %a = load i32, ptr %0, !tbaa !1
  %b = load i32, ptr %1
  %c = load i32, ptr %2, !tbaa !3
  %d = load i32, ptr @word
  %e = load i64, ptr %3
  %new = call ptr @new(i64 8)
  %a2 = load i32, ptr %0, !tbaa !1
  %b2 = load i32, ptr %1
  %c2 = load i32, ptr %2, !tbaa !3
  %d2 = load i32, ptr @word
  %e2 = load i64, ptr %3
  call void @four(i32 %a2, i32 %b2, i32 %c2, i32 %d2)
  call void @four(i32 %a, i32 %b, i32 %c, i32 %d)
  %f = sub i64 %e, %e2
  call void @use64(i64 %f)
  ret void
}
; CHECK-LABEL: @freestanding
; CHECK:         call ptr @new
; CHECK-NEXT:    load i64
define i64 @freestanding(ptr %0) "no-builtins" {
  store i64 3, ptr %0
  %2 = call ptr @new(i64 8)
  %3 = load i64, ptr %0
  ret i64 %3
}
declare noalias ptr @new(i64) memory(inaccessiblemem: readwrite, errnomem: write)

; Comparisons with constants that follow from the branches above.
; CHECK-LABEL: @implied
; CHECK:         br i1 {{.*}}, label %[[SMALL:.*]], label %[[LARGE:.*]]
; CHECK:       [[SMALL]]:
; CHECK-NEXT:    [[A:%.*]] = icmp ult i32 %0, 9
; CHECK-NEXT:    [[B:%.*]] = icmp eq i32 %0, 9
; CHECK-NEXT:    call void @flags(i1 true, i1 [[A]], i1 false, i1 [[B]])
; CHECK-NEXT:    [[C:%.*]] = icmp sgt i32 %0, 0
; CHECK-NEXT:    call void @flags(i1 true, i1 true, i1 [[C]], i1 false)
; CHECK:       [[LARGE]]:
; CHECK-NEXT:    [[LT:%.*]] = icmp slt i32 %0, 0
; CHECK-NEXT:    [[GT:%.*]] = icmp ugt i32 %0, 10
; CHECK-NEXT:    call void @flags(i1 [[LT]], i1 true, i1 [[GT]], i1 false)
; CHECK:         call void @flags(i1 true, i1 true, i1 false, i1 false)
define void @implied(i32 %0, ptr %1) {
  %t = icmp ult i32 %0, 10
  br i1 %t, label %small, label %large
small:
  %a = icmp ult i32 %0, 10
  %b = icmp ult i32 %0, 9
  %c = icmp eq i32 %0, 10
  %d = icmp eq i32 %0, 9
  call void @flags(i1 %a, i1 %b, i1 %c, i1 %d)
  %e = icmp sgt i32 %0, -1
  %f = icmp slt i32 %0, 10
  %g = icmp sgt i32 %0, 0
  %h = icmp ugt i32 %0, 9
  call void @flags(i1 %e, i1 %f, i1 %g, i1 %h)
  br label %end
large:
  %i = icmp slt i32 %0, 0
  %j = icmp ne i32 %0, 9
  %k = icmp ugt i32 %0, 10
  %l = icmp ule i32 %0, 9
  call void @flags(i1 %i, i1 %j, i1 %k, i1 %l)
  %m = icmp eq ptr %1, null
  br i1 %m, label %end, label %pointer
pointer:
  %n = icmp ne ptr %1, null
  %o = icmp ugt ptr %1, null
  %p = icmp eq ptr %1, null
  %q = icmp eq i32 %0, 0
  call void @flags(i1 %n, i1 %o, i1 %p, i1 %q)
  br label %end
end:
  ret void
}

; The second call is the first, which has no use below the branch before that.
; CHECK-LABEL: @implied_equal
; CHECK:         call void @flags(i1 false, i1 false, i1 false, i1 false)
define void @implied_equal(i32 %0) {
  %a = call i32 @pure(i32 %0)
  %t = icmp ult i32 %a, 10
  br i1 %t, label %small, label %end
small:
  %b = call i32 @pure(i32 %0)
  %c = icmp ugt i32 %b, 9
  call void @flags(i1 %c, i1 false, i1 false, i1 false)
  br label %end
end:
  ret void
}

; The block has another way in.
; CHECK-LABEL: @not_implied
; CHECK:         br i1
; CHECK:         br i1
; CHECK:         [[A:%.*]] = icmp eq i32 %0, 1
; CHECK-NEXT:    [[B:%.*]] = icmp ne i32 %0, 1
; CHECK-NEXT:    call void @flags(i1 [[A]], i1 [[B]], i1 false, i1 false)
define void @not_implied(i32 %0, i1 %1) {
  br i1 %1, label %test, label %other
test:
  %t = icmp eq i32 %0, 1
  br i1 %t, label %both, label %end
other:
  br label %both
both:
  %a = icmp eq i32 %0, 1
  %b = icmp ne i32 %0, 1
  call void @flags(i1 %a, i1 %b, i1 false, i1 false)
  br label %end
end:
  ret void
}

; A phi, each of whose operands is decided: by the edge itself, by a block above
; or as a constant.
; CHECK-LABEL: @implied_phi
; CHECK:         [[P:%.*]] = phi i32
; CHECK-NEXT:    [[B:%.*]] = icmp sgt i32 [[P]], 5
; CHECK-NEXT:    call void @flags(i1 true, i1 [[B]], i1 false, i1 false)
; CHECK:         [[Q:%.*]] = phi i32
; CHECK-NEXT:    [[C:%.*]] = icmp eq i32 [[Q]], 0
; CHECK-NEXT:    call void @flags(i1 [[C]], i1 false, i1 false, i1 false)
define void @implied_phi(i32 %0, i32 %1, i32 %2) {
  %t = icmp eq i32 %0, 0
  br i1 %t, label %second, label %merge
second:
  %u = icmp eq i32 %1, 0
  br i1 %u, label %third, label %above
above:
  call void @clobber()
  br label %merge
third:
  %v = icmp eq i32 %2, 7
  br i1 %v, label %merge, label %last
merge:
  %p = phi i32 [ %0, %3 ], [ %1, %above ], [ 5, %third ]
  %a = icmp ne i32 %p, 0
  %b = icmp sgt i32 %p, 5
  call void @flags(i1 %a, i1 %b, i1 false, i1 false)
  br label %last
last:
  %q = phi i32 [ 0, %merge ], [ %2, %third ]
  %c = icmp eq i32 %q, 0
  call void @flags(i1 %c, i1 false, i1 false, i1 false)
  ret void
}

; The operands disagree, or the edge tests another value.
; CHECK-LABEL: @not_implied_phi
; CHECK:         [[P:%.*]] = phi i32
; CHECK-NEXT:    [[Q:%.*]] = phi i32
; CHECK-NEXT:    [[A:%.*]] = icmp eq i32 [[P]], 0
; CHECK-NEXT:    [[B:%.*]] = icmp eq i32 [[Q]], 0
; CHECK-NEXT:    call void @flags(i1 [[A]], i1 [[B]], i1 false, i1 false)
define void @not_implied_phi(i32 %0, i32 %1, i32 %2) {
  %t = icmp eq i32 %0, 0
  br i1 %t, label %merge, label %other
other:
  %u = icmp eq i32 %2, 0
  br i1 %u, label %merge, label %end
merge:
  %p = phi i32 [ %0, %3 ], [ 7, %other ]
  %q = phi i32 [ %0, %3 ], [ %1, %other ]
  %a = icmp eq i32 %p, 0
  %b = icmp eq i32 %q, 0
  call void @flags(i1 %a, i1 %b, i1 false, i1 false)
  br label %end
end:
  ret void
}

@weak = extern_weak global i32
; CHECK-LABEL: @globals
; CHECK-NEXT:    [[A:%.*]] = icmp eq ptr @weak, null
; CHECK-NEXT:    call void @flags(i1 false, i1 true, i1 [[A]], i1 false)
define void @globals() {
  %a = icmp eq ptr @word, null
  %b = icmp ne ptr null, @word
  %c = icmp eq ptr @weak, null
  call void @flags(i1 %a, i1 %b, i1 %c, i1 false)
  ret void
}
!llvm.errno.tbaa = !{!1}

; Of the internal variables, only @hidden is one that no pointer from elsewhere
; may point to.
@hidden = internal global [2 x i32] zeroinitializer
@stored = internal global [2 x i32] zeroinitializer
@passed = internal global [2 x i32] zeroinitializer
@pointer = global ptr @stored
declare void @take(ptr)

; CHECK-LABEL: @uncaptured
; CHECK:         store i32 1, ptr [[HIDDEN:@[^,]+]],
; CHECK-NEXT:    store i32 1, ptr [[STORED:@[^,]+]],
; CHECK-NEXT:    store i32 1, ptr [[PASSED:@[^,]+]],
; CHECK-NEXT:    store i32 2, ptr %
; CHECK-NEXT:    load i32, ptr [[STORED]],
; CHECK-NEXT:    load i32, ptr [[PASSED]],
; CHECK-NEXT:    call void @take(ptr [[PASSED]])
; CHECK-NEXT:    load i32, ptr [[HIDDEN]],
define i32 @uncaptured(i1 %0, ptr %1, ptr %2, i64 %3) {
  br i1 %0, label %a, label %b
a:
  br label %b
b:
  %p = phi ptr [ %1, %4 ], [ %2, %a ]
  store i32 1, ptr @hidden
  store i32 1, ptr @stored
  store i32 1, ptr @passed
  store i32 2, ptr %p
  %s = load i32, ptr @stored
  %t = load i32, ptr @passed
  %h = load i32, ptr @hidden
  call void @take(ptr @passed)
  %i = load i32, ptr @hidden
  %x = add i32 %s, %t
  %y = add i32 %x, %h
  %z = add i32 %y, %i
  ret i32 %z
}

; One index from two addresses: 16 bytes apart, then 2.
; CHECK-LABEL: @same_index
; CHECK:         store i32 %2, ptr
; CHECK-NEXT:    ret i32 %1
define i32 @same_index(i64 %0, i32 %1, i32 %2) {
  %p = getelementptr i32, ptr getelementptr (i8, ptr @word, i64 16), i64 %0
  %q = getelementptr i32, ptr getelementptr (i8, ptr @word, i64 32), i64 %0
  store i32 %1, ptr %p
  store i32 %2, ptr %q
  %r = load i32, ptr %p
  ret i32 %r
}
; CHECK-LABEL: @same_index_overlaps
; CHECK:         store i32 %2, ptr
; CHECK-NEXT:    load i32
define i32 @same_index_overlaps(i64 %0, i32 %1, i32 %2) {
  %p = getelementptr i32, ptr getelementptr (i8, ptr @word, i64 16), i64 %0
  %q = getelementptr i32, ptr getelementptr (i8, ptr @word, i64 18), i64 %0
  store i32 %1, ptr %p
  store i32 %2, ptr %q
  %r = load i32, ptr %p
  ret i32 %r
}

; A branch on its condition decides a select, but not behind a block with two predecessors.
; CHECK-LABEL: @selected
; CHECK:         [[T:%.*]] = select i1 %3, i1 %4, i1 %0
; CHECK:         call void @use(i32 %1)
; CHECK-NEXT:    call void @use1(i1 [[T]])
; CHECK:         call void @use(i32 %2)
; CHECK:         call void @use(i32 [[S:%.*]])
; CHECK:         phi i32 [ %1, {{.*}} ], [ [[S]], {{.*}} ]
define i32 @selected(i1 %0, i32 %1, i32 %2, i1 %3, i1 %4) {
  %s = select i1 %0, i32 %1, i32 %2
  %t = select i1 %3, i1 %4, i1 %0
  br i1 %0, label %a, label %b
a:
  call void @use(i32 %s)
  call void @use1(i1 %t)
  br label %join
b:
  call void @use(i32 %s)
  br i1 %3, label %join, label %last
last:
  br i1 %0, label %join, label %join
join:
  call void @use(i32 %s)
  br i1 %0, label %c, label %end
c:
  br label %end
end:
  %p = phi i32 [ %s, %c ], [ %s, %join ]
  ret i32 %p
}

declare void @see(i32) memory(none)
declare void @see1(i1) memory(none)

; Both ways load the same memory. The facts about one load do not hold for all.
; CHECK-LABEL: @loaded_in_both
; CHECK:         [[A:%.*]] = load i32, ptr %0, align 4{{$}}
; CHECK:         [[B:%.*]] = load i32, ptr %0, align 4{{$}}
; CHECK:         [[P:%.*]] = phi i32 [ [[A]], {{.*}} ], [ [[B]], {{.*}} ]
; CHECK-NEXT:    call void @see(i32 [[P]])
; CHECK-NEXT:    call void @see(i32 [[P]])
; CHECK-NEXT:    ret
define void @loaded_in_both(ptr %0, i1 %1) {
  br i1 %1, label %b, label %a
a:
  %x = load i32, ptr %0, !range !12
  call void @see(i32 %x)
  br label %join
b:
  %y = load i32, ptr %0
  call void @see1(i1 %1)
  br label %join
join:
  %z = load i32, ptr %0
  call void @see(i32 %z)
  %again = load i32, ptr %0
  call void @see(i32 %again)
  ret void
}

; One way does not load it, and also leads elsewhere.
; CHECK-LABEL: @loaded_in_one
; CHECK-COUNT-2: load i32, ptr %0
; CHECK-NEXT:    ret
define i32 @loaded_in_one(ptr %0, i1 %1) {
  br i1 %1, label %a, label %join
a:
  %x = load i32, ptr %0
  call void @see(i32 %x)
  br label %join
join:
  %z = load i32, ptr %0
  ret i32 %z
}

; One way does not load it, so it does that before the join.
; CHECK-LABEL: @load_before_join
; CHECK:         [[A:%.*]] = load i32, ptr %0
; CHECK:         [[B:%.*]] = load i32, ptr %0
; CHECK-NEXT:    br label
; CHECK:         [[P:%.*]] = phi i32 [ [[A]], {{.*}} ], [ [[B]], {{.*}} ]
; CHECK-NEXT:    ret i32 [[P]]
define i32 @load_before_join(ptr %0, i1 %1) {
  br i1 %1, label %a, label %b
a:
  %x = load i32, ptr %0
  call void @see(i32 %x)
  br label %c
b:
  br label %c
c:
  %y = load i32, ptr %0
  ret i32 %y
}

; The call before the load may not return.
; CHECK-LABEL: @call_before_load
; CHECK:         call void @see(
; CHECK:         call void @see(
; CHECK-NEXT:    load i32, ptr %0
define i32 @call_before_load(ptr %0, i1 %1) {
  br i1 %1, label %a, label %b
a:
  %x = load i32, ptr %0
  call void @see(i32 %x)
  br label %c
b:
  br label %c
c:
  call void @see(i32 1)
  %y = load i32, ptr %0
  ret i32 %y
}

; Neither way loads it, or one of three.
; CHECK-LABEL: @load_after_join
; CHECK:         [[A:%.*]] = load i32, ptr %0
; CHECK-NEXT:    call void @see(i32 [[A]])
; CHECK:         [[B:%.*]] = load i32, ptr %0
; CHECK-NEXT:    ret i32 [[B]]
define i32 @load_after_join(ptr %0, i32 %1) {
  switch i32 %1, label %a [ i32 0, label %b
                            i32 1, label %c ]
a:
  %x = load i32, ptr %0
  call void @see(i32 %x)
  br label %d
b:
  br label %d
c:
  br label %d
d:
  %y = load i32, ptr %0
  ret i32 %y
}

; Two ways lead through one block, where one way knows nothing.
; CHECK-LABEL: @shared_way
; CHECK:         call void @clobber()
; CHECK:         load i32, ptr %0
; CHECK-NEXT:    call void @see(
; CHECK:         load i32, ptr %0
; CHECK-NEXT:    ret
define i32 @shared_way(ptr %0, i1 %1, i32 %2) {
  br i1 %1, label %x, label %y
x:
  store i32 1, ptr %0
  br label %e
y:
  call void @clobber()
  br label %e
e:
  switch i32 %2, label %a [ i32 0, label %b
                            i32 1, label %c ]
a:
  %u = load i32, ptr %0
  call void @see(i32 %u)
  br label %d
b:
  br label %d
c:
  br label %d
d:
  %v = load i32, ptr %0
  ret i32 %v
}

; The load is not for each way into the join.
; CHECK-LABEL: @load_below_join
; CHECK:         call void @clobber()
; CHECK-NEXT:    br label
; CHECK:         load i32, ptr %0
; CHECK-NEXT:    ret
define i32 @load_below_join(ptr %0, i1 %1, i1 %2) {
  br i1 %1, label %x, label %y
x:
  store i32 1, ptr %0
  br label %e
y:
  call void @clobber()
  br label %e
e:
  br i1 %2, label %a, label %b
a:
  %v = load i32, ptr %0
  ret i32 %v
b:
  ret i32 0
}

; The first iteration, which loads from %a, may be the only one.
; CHECK-LABEL: @next_address
; CHECK-NEXT:    load i32, ptr %0
; CHECK-NEXT:    br label
; CHECK:         load i32, ptr %{{.*}}
define i32 @next_address(ptr %a, ptr %q, i32 %n) {
  %w = load i32, ptr %a
  br label %loop
loop:
  %p = phi ptr [ %a, %0 ], [ %q, %one ], [ %q, %two ]
  %i = phi i32 [ 0, %0 ], [ %j, %one ], [ %j, %two ]
  %x = load i32, ptr %p
  %j = add i32 %i, 1
  %c = icmp slt i32 %j, %n
  br i1 %c, label %latch, label %exit
latch:
  %d = icmp eq i32 %x, 3
  br i1 %d, label %one, label %two
one:
  br label %loop
two:
  store i32 %j, ptr %q
  br label %loop
exit:
  %y = add i32 %x, %w
  ret i32 %y
}

; Constants created before the phi take ids too.
; CHECK-LABEL: @end_of_loop
; CHECK:         [[A:%.*]] = load i32, ptr %0
; CHECK:         [[P:%.*]] = phi i32 [ [[A]], {{.*}} ], [ [[B:%.*]], {{.*}} ]
; CHECK-NEXT:    call void @use(i32 [[P]])
; CHECK-NEXT:    [[B]] = load i32, ptr %0
; CHECK-NEXT:    icmp eq i32 [[B]], 7
define void @end_of_loop(ptr %0) {
  %a = load i32, ptr %0
  %c = icmp ult i32 %a, 5
  br i1 %c, label %loop, label %exit
loop:
  %d = icmp ult i32 %a, 6
  call void @see1(i1 %d)
  br label %body
body:
  %x = load i32, ptr %0
  call void @use(i32 %x)
  %y = load i32, ptr %0
  %e = icmp eq i32 %y, 7
  br i1 %e, label %exit, label %body
exit:
  ret void
}

; The address is a phi too: a walk along a list.
; CHECK-LABEL: @end_of_list
; CHECK:         [[A:%.*]] = load ptr, ptr %0
; CHECK:         [[P:%.*]] = phi ptr [ [[A]], {{.*}} ], [ [[N:%.*]], {{.*}} ]
; CHECK-NEXT:    [[N]] = load ptr, ptr [[P]]
; CHECK-NEXT:    icmp eq ptr [[N]], null
; CHECK-NOT:     load
; CHECK:         ret ptr [[P]]
define ptr @end_of_list(ptr %0) {
  %a = load ptr, ptr %0
  %c = icmp eq ptr %a, null
  br i1 %c, label %empty, label %loop
loop:
  %p = phi ptr [ %0, %1 ], [ %q, %loop ]
  %q = load ptr, ptr %p
  %n = load ptr, ptr %q
  %d = icmp eq ptr %n, null
  br i1 %d, label %exit, label %loop
exit:
  ret ptr %q
empty:
  ret ptr null
}

; The loop writes what it has loaded, so it is the same each time.
; CHECK-LABEL: @same_in_loop
; CHECK:         [[A:%.*]] = load i32, ptr %0
; CHECK-NOT:     load
; CHECK-NOT:     phi
; CHECK:         ret i32 [[A]]
define i32 @same_in_loop(ptr %0, i1 %1) {
  %a = load i32, ptr %0
  br label %loop
loop:
  %x = load i32, ptr %0
  store i32 0, ptr %0
  call void @use(i32 0)
  store i32 %x, ptr %0
  br i1 %1, label %exit, label %loop
exit:
  ret i32 %x
}

; The search for the last write to %p ends at its limit of 100 writes, at the
; second store, which is gone.
; CHECK-LABEL: @search_limit
; CHECK-COUNT-1: store i32
; CHECK-NOT:     store i32
; CHECK:         ret i32 7
define i32 @search_limit(ptr noalias %p, ptr noalias %a) {
  store i32 7, ptr %p
  store i32 7, ptr %p
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a
  store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a store i8 0, ptr %a store i8 1, ptr %a
  %v = load i32, ptr %p
  ret i32 %v
}

!12 = !{i32 0, i32 9}

; icmp ne (select c, x, null), null => c, if x is not null
; CHECK-LABEL: @select_or_null
; CHECK:         br i1 %1, label
; CHECK:         [[N:%.*]] = xor i1 %1, true
; CHECK-NEXT:    call void @use1(i1 [[N]])
; CHECK-NEXT:    [[O:%.*]] = icmp eq i1 [[N]], false
; CHECK-NEXT:    call void @use1(i1 [[O]])
; CHECK:         [[S:%.*]] = select i1 %1, ptr %2, ptr null
; CHECK-NEXT:    [[C:%.*]] = icmp eq ptr [[S]], null
; CHECK-NEXT:    call void @use1(i1 [[C]])
; CHECK-NEXT:    [[W:%.*]] = select i1 %1, ptr %0, ptr %2
; CHECK-NEXT:    [[G:%.*]] = icmp eq ptr [[W]], null
; CHECK-NEXT:    call void @use1(i1 [[G]])
; CHECK:         call void @use1(i1 %1)
; CHECK-NEXT:    br label
define void @select_or_null(ptr %0, i1 %1, ptr %2) {
  %v = load i32, ptr %0
  %s = select i1 %1, ptr %0, ptr null
  %c = icmp ne ptr %s, null
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr %s
  br label %b
b:
  %t = select i1 %1, ptr null, ptr %0
  %d = icmp ne ptr %t, null
  call void @use1(i1 %d)
  %f = icmp eq i1 %d, false
  call void @use1(i1 %f)
  %u = select i1 %1, ptr %2, ptr null
  %e = icmp eq ptr %u, null
  call void @use1(i1 %e)
  %w = select i1 %1, ptr %0, ptr %2
  %g = icmp eq ptr %w, null
  call void @use1(i1 %g)
  %h = icmp eq ptr %2, null
  br i1 %h, label %exit, label %known
known:
  %i = icmp ne ptr %u, null
  call void @use1(i1 %i)
  br label %exit
exit:
  ret void
}

; A branch decides other comparisons of its operands, but not of the other sign.
; CHECK-LABEL: @implied_comparisons(
; CHECK:         br i1
; CHECK:         call void @use1(i1 false)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    [[U:%.*]] = icmp ult i32 %0, %1
; CHECK-NEXT:    call void @use1(i1 [[U]])
; CHECK:         call void @use1(i1 true)
; CHECK-NEXT:    [[E:%.*]] = icmp eq i32 %0, %1
; CHECK-NEXT:    call void @use1(i1 [[E]])
; CHECK:         br i1
; CHECK:         call void @use1(i1 false)
; CHECK:         call void @use1(i1 true)
; CHECK-NEXT:    [[F:%.*]] = fcmp olt float %2, %3
; CHECK-NEXT:    call void @use1(i1 [[F]])
; CHECK-NEXT:    ret void
define void @implied_comparisons(i32 %0, i32 %1, float %2, float %3) {
  %c = icmp slt i32 %0, %1
  br i1 %c, label %a, label %b
a:
  %a1 = icmp sle i32 %1, %0
  call void @use1(i1 %a1)
  %a2 = icmp ne i32 %0, %1
  call void @use1(i1 %a2)
  %a3 = icmp ult i32 %0, %1
  call void @use1(i1 %a3)
  br label %e
b:
  %b1 = icmp sle i32 %1, %0
  call void @use1(i1 %b1)
  %b2 = icmp eq i32 %0, %1
  call void @use1(i1 %b2)
  br label %e
e:
  %d = fcmp oge float %2, %3
  br i1 %d, label %g, label %h
g:
  %g1 = fcmp uno float %3, %2
  call void @use1(i1 %g1)
  ret void
h:
  %h1 = fcmp ult float %2, %3
  call void @use1(i1 %h1)
  %h2 = fcmp olt float %2, %3
  call void @use1(i1 %h2)
  ret void
}

; A value above another unsigned one is not 0.
; CHECK-LABEL: @above_is_not_zero(
; CHECK:         call void @use1(i1 false)
; CHECK-NEXT:    [[X:%.*]] = icmp eq i32 %0, 0
; CHECK-NEXT:    call void @use1(i1 [[X]])
; CHECK:         [[Y:%.*]] = icmp eq i32 %1, 0
; CHECK-NEXT:    call void @use1(i1 [[Y]])
define void @above_is_not_zero(i32 %0, i32 %1) {
  %c = icmp ult i32 %0, %1
  br i1 %c, label %a, label %b
a:
  %y = icmp eq i32 %1, 0
  call void @use1(i1 %y)
  %x = icmp eq i32 %0, 0
  call void @use1(i1 %x)
  ret void
b:
  %z = icmp eq i32 %1, 0
  call void @use1(i1 %z)
  ret void
}

; The phi and the select are 0 in each iteration. Those of the second pair are not.
; CHECK-LABEL: @constant_in_loop(
; CHECK:         [[P:%.*]] = phi i8 [ 0, %2 ], [ [[S:%.*]], %{{.*}} ]
; CHECK-NOT:     phi
; CHECK:         [[S]] = select i1 %1, i8 1, i8 [[P]]
; CHECK:         call void @use8(i8 0)
; CHECK-NEXT:    call void @use8(i8 [[S]])
define void @constant_in_loop(i1 %0, i1 %1) {
  br label %loop
loop:
  %p = phi i8 [ 0, %2 ], [ %s, %loop ]
  %q = phi i8 [ 0, %2 ], [ %t, %loop ]
  %r = select i1 %0, i8 0, i8 %p
  %s = select i1 %1, i8 %r, i8 0
  %t = select i1 %1, i8 1, i8 %q
  call void @use8(i8 %s)
  call void @use8(i8 %t)
  br i1 %0, label %loop, label %exit
exit:
  ret void
}
declare void @use8(i8)

; The condition of a select limits its arm, here to 64 and to -5.
; CHECK-LABEL: @clamped(
; CHECK:         call void @use1(i1 false)
; CHECK-NEXT:    [[A:%.*]] = icmp ugt i64
; CHECK-NEXT:    call void @use1(i1 [[A]])
; CHECK:         call void @use1(i1 true)
; CHECK-NEXT:    ret void
define void @clamped(i64 %0, i32 %1) {
  %c = icmp ult i64 %0, 64
  %m = select i1 %c, i64 %0, i64 64
  %a = icmp ugt i64 %m, 64
  call void @use1(i1 %a)
  %b = icmp ugt i64 %m, 63
  call void @use1(i1 %b)
  %d = icmp slt i32 %1, -5
  %n = select i1 %d, i32 -5, i32 %1
  %e = icmp sge i32 %n, -5
  call void @use1(i1 %e)
  ret void
}

; The load becomes a value whose sign bit is clear. No instcombine follows.
; CHECK-LABEL: @forwarded_bits(
; CHECK:         call void @use1(i1 true)
; CHECK-NEXT:    [[A:%.*]] = icmp sgt i32 {{.*}}, 2
; CHECK-NEXT:    call void @use1(i1 [[A]])
define void @forwarded_bits(ptr %p, i32 %0) {
  %a = and i32 %0, 12
  %b = lshr i32 %a, 2
  store i32 %b, ptr %p
  %l = load i32, ptr %p
  %c = icmp sgt i32 %l, -1
  call void @use1(i1 %c)
  %d = icmp sgt i32 %l, 2
  call void @use1(i1 %d)
  ret void
}

; The minimum is an arm of another select, or an operand of a phi.
; CHECK-LABEL: @clamped_twice(
; CHECK:         call void @use1(i1 false)
; CHECK-NEXT:    [[A:%.*]] = icmp ugt i32 {{.*}}, 127
; CHECK-NEXT:    call void @use1(i1 [[A]])
; CHECK:         call void @use1(i1 true)
; CHECK-NEXT:    ret void
define void @clamped_twice(i32 %0, i1 %1) {
entry:
  %c = icmp ult i32 %0, 128
  %m = select i1 %c, i32 %0, i32 128
  %n = select i1 %1, i32 1, i32 %m
  %a = icmp ugt i32 %n, 128
  call void @use1(i1 %a)
  %b = icmp ugt i32 %n, 127
  call void @use1(i1 %b)
  br i1 %1, label %a1, label %b1
a1:
  br label %m1
b1:
  br label %m1
m1:
  %p = phi i32 [ %m, %a1 ], [ 1, %b1 ]
  %d = icmp sgt i32 %p, -1
  call void @use1(i1 %d)
  ret void
}

; Only a block that one case leads to knows the value.
; CHECK-LABEL: @case_value(
; CHECK:         call void @use8(i8 %0)
; CHECK:         call void @use8(i8 7)
; CHECK:         call void @use8(i8 %0)
; CHECK-NEXT:    ret void
define void @case_value(i8 %0) {
  switch i8 %0, label %d [
    i8 1, label %two
    i8 2, label %two
    i8 7, label %one
  ]
two:
  call void @use8(i8 %0)
  ret void
one:
  call void @use8(i8 %0)
  ret void
d:
  call void @use8(i8 %0)
  ret void
}

; A minimum is at most each operand, also if the other one is not known.
; CHECK-LABEL: @nested_min_max(
; CHECK:         call void @use1(i1 true)
; CHECK-NEXT:    [[A:%.*]] = icmp ult i32 {{.*}}, 256
; CHECK-NEXT:    call void @use1(i1 [[A]])
; CHECK:         call void @use1(i1 false)
; CHECK-NEXT:    [[B:%.*]] = icmp sgt i32 {{.*}}, 5
; CHECK-NEXT:    call void @use1(i1 [[B]])
; CHECK-NEXT:    ret void
define void @nested_min_max(i32 %0, i32 %1, i1 %2) {
  %m = call i32 @llvm.umin.i32(i32 %1, i32 256)
  %n = call i32 @llvm.umin.i32(i32 %0, i32 %m)
  %o = select i1 %2, i32 1, i32 %n
  %a = icmp sgt i32 %o, -1
  call void @use1(i1 %a)
  %b = icmp ult i32 %o, 256
  call void @use1(i1 %b)
  %p = call i32 @llvm.smax.i32(i32 %1, i32 5)
  %q = call i32 @llvm.smax.i32(i32 %0, i32 %p)
  %g = icmp slt i32 %q, 5
  call void @use1(i1 %g)
  %h = icmp sgt i32 %q, 5
  call void @use1(i1 %h)
  ret void
}
declare i32 @llvm.umin.i32(i32, i32)
declare i32 @llvm.smax.i32(i32, i32)
