; RUN: miniopt -verify -passes=switch-to-lookup -S %s -o - | FileCheck %s
; Not with another code model than the small one.
; RUN: sed 's/^;FLAG//' %s | miniopt -passes=switch-to-lookup -S - -o - | FileCheck %s --check-prefix=NONE
;FLAG !llvm.module.flags = !{!0}
;FLAG !0 = !{i32 1, !"Code Model", i32 4}

; NONE-NOT:     = private unnamed_addr constant [{{[0-9]+}} x i32]
; NONE-COUNT-10: switch i32

; The table has distances from its start.
; CHECK:      @0 = private unnamed_addr constant [3 x i32] [
; CHECK-SAME:   i32 trunc (i64 sub (i64 ptrtoint (ptr @a to i64), i64 ptrtoint (ptr @0 to i64)) to i32),
; CHECK-SAME:   i32 trunc (i64 sub (i64 ptrtoint (ptr getelementptr (i8, ptr @b, i64 4) to i64), i64 ptrtoint (ptr @0 to i64)) to i32),
; CHECK-SAME:   i32 trunc (i64 sub (i64 ptrtoint (ptr @function to i64), i64 ptrtoint (ptr @0 to i64)) to i32)], align 4
; CHECK-NEXT: @1 = private unnamed_addr constant [3 x i32] [i32 trunc ({{.*}}@a {{.*}}@1 {{.*}}), i32 0, i32 trunc ({{.*}}@c {{.*}}@1 {{.*}})], align 4
; CHECK-NEXT: @2 = private unnamed_addr constant [3 x i32] [i32 trunc ({{.*}}@b, i64 8){{.*}}
; CHECK-NOT:  = private unnamed_addr constant [{{[0-9]+}} x i32]

@a = private unnamed_addr constant [5 x i8] c"zero\00"
@b = internal global [2 x i32] [i32 1, i32 2]
@c = private unnamed_addr constant [4 x i8] c"two\00"
@empty = internal global {} zeroinitializer
@other = global i32 1
@weak = extern_weak dso_local global i32
@thread = internal thread_local global i32 1
$group = comdat any
@in_group = internal global i32 1, comdat($group)
declare void @unknown()
define internal void @function() {
  ret void
}

; A GEP from the table would say that the result points into the table, which is constant.
; CHECK-LABEL: @addresses(
; CHECK:         [[I:%.*]] = zext i32 %0 to i64
; CHECK-NEXT:    [[E:%.*]] = getelementptr inbounds nuw [4 x i8], ptr @0, i64 [[I]]
; CHECK-NEXT:    [[D:%.*]] = load i32, ptr [[E]], align 4
; CHECK-NEXT:    [[T:%.*]] = ptrtoint ptr @0 to i64
; CHECK-NEXT:    [[X:%.*]] = sext i32 [[D]] to i64
; CHECK-NEXT:    [[S:%.*]] = add i64 [[T]], [[X]]
; CHECK-NEXT:    [[P:%.*]] = inttoptr i64 [[S]] to ptr
; CHECK-NEXT:    br label
define ptr @addresses(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ @a, %c0 ], [ getelementptr (i8, ptr @b, i64 4), %c1 ], [ @function, %c2 ], [ @c, %d ]
  ret ptr %r
}

; 0 is null.
; CHECK-LABEL: @strings_and_null(
; CHECK:         [[D:%.*]] = load i32, ptr {{.*}}, align 4
; CHECK:         [[P:%.*]] = inttoptr i64 {{.*}} to ptr
; CHECK-NEXT:    [[N:%.*]] = icmp eq i32 [[D]], 0
; CHECK-NEXT:    select i1 [[N]], ptr null, ptr [[P]]
define ptr @strings_and_null(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ @a, %c0 ], [ null, %c1 ], [ @c, %c2 ], [ null, %d ]
  ret ptr %r
}

; The end of @b may be the address of the table, which matters only if there is a null.
; CHECK-LABEL: @end_of_object(
; CHECK-NOT:     switch
; CHECK:         inttoptr
define ptr @end_of_object(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ getelementptr (i8, ptr @b, i64 8), %c0 ], [ @a, %c1 ], [ @c, %c2 ], [ @b, %d ]
  ret ptr %r
}

; CHECK-LABEL: @end_of_object_and_null(
; CHECK-NEXT:    switch
define ptr @end_of_object_and_null(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ getelementptr (i8, ptr @b, i64 8), %c0 ], [ @a, %c1 ], [ null, %c2 ], [ @b, %d ]
  ret ptr %r
}

; CHECK-LABEL: @no_size_and_null(
; CHECK-NEXT:    switch
define ptr @no_size_and_null(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ @empty, %c0 ], [ @a, %c1 ], [ null, %c2 ], [ @b, %d ]
  ret ptr %r
}

; The distance to a symbol of another module, one that may not exist, a thread-local one, and a local one that the linker
; may discard with its comdat.
; CHECK-LABEL: @symbol_of_other_module(
; CHECK-NEXT:    switch
define ptr @symbol_of_other_module(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ @a, %c0 ], [ @other, %c1 ], [ @c, %c2 ], [ @b, %d ]
  ret ptr %r
}

; CHECK-LABEL: @declared_function(
; CHECK-NEXT:    switch
define ptr @declared_function(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ @a, %c0 ], [ @unknown, %c1 ], [ @c, %c2 ], [ @b, %d ]
  ret ptr %r
}

; CHECK-LABEL: @extern_weak(
; CHECK-NEXT:    switch
define ptr @extern_weak(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ @a, %c0 ], [ @weak, %c1 ], [ @c, %c2 ], [ @b, %d ]
  ret ptr %r
}

; CHECK-LABEL: @thread_local(
; CHECK-NEXT:    switch
define ptr @thread_local(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ @a, %c0 ], [ @thread, %c1 ], [ @c, %c2 ], [ @b, %d ]
  ret ptr %r
}

; CHECK-LABEL: @local_in_comdat(
; CHECK-NEXT:    switch
define ptr @local_in_comdat(i32 %0) {
  switch i32 %0, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %e
c1:
  br label %e
c2:
  br label %e
d:
  br label %e
e:
  %r = phi ptr [ @a, %c0 ], [ @in_group, %c1 ], [ @c, %c2 ], [ @b, %d ]
  ret ptr %r
}
