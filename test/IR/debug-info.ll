; Debug info must not change the code, and follows the values.
; RUN: llvm-as %s -o %t.1 && opt -discard-value-names %t.1 -o %t.bc
; RUN: miniopt -verify -passes=simplifycfg %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefixes=CHECK,CFG
; RUN: miniopt -verify -passes=register-promotion,sroa %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=SROA
; RUN: miniopt -verify -passes=instcombine %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=IC
; RUN: miniopt -verify -passes=loop-rotate %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=ROTATE
; RUN: miniopt -verify -passes=loop-unroll,instcombine %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=UNROLL
; RUN: miniopt -verify -passes=jump-threading %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=THREAD
; RUN: miniopt -verify -passes=indvar-widen %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=WIDEN
; RUN: miniopt -verify -passes=loop-deletion %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=DELETE
; RUN: miniopt -verify -passes=inline %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=INLINE
; RUN: miniopt -verify -passes=tail-recursion %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=TAIL
; RUN: miniopt -verify -passes=register-promotion %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=PROMOTE
; RUN: miniopt -verify -passes=memory-records %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=MEMORY
; RUN: miniopt -verify -passes=loop-vectorize %t.bc -o %t.1 && opt -passes=verify -S %t.1 | FileCheck %s --check-prefix=VECTOR

; Metadata that has only the locations of the loop keeps no empty block.
; CHECK-LABEL: @loop_locations(
; CHECK:         br i1 %{{.*}}, label %[[H:.*]], label %{{.*}}
; CHECK-NOT:     br label
; CHECK:         ret void
define void @loop_locations(i32 %n) !dbg !5 {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %next, %latch ]
  %next = add i32 %i, 1
  call void @use(i32 %i)
  %c = icmp slt i32 %next, %n
  br i1 %c, label %latch, label %exit
latch:
  br label %header, !dbg !6, !llvm.loop !7
exit:
  ret void
}

; The parameter is another value in each iteration.
; TAIL-LABEL: @tail(
; TAIL-NEXT:    br label %[[H:.*]]
; TAIL:       [[H]]:
; TAIL-NEXT:    %[[N:.*]] = phi i32
; TAIL-NEXT:    #dbg_value(i32 %[[N]], !{{[0-9]+}}, !DIExpression(),
; TAIL-NEXT:    call void @use(i32 %[[N]])
; TAIL-NEXT:    add
; TAIL-NEXT:    br label %[[H]], !dbg
define void @tail(i32 %n) !dbg !78 {
    #dbg_value(i32 %n, !80, !DIExpression(), !79)
  call void @use(i32 %n)
  %m = add i32 %n, 1
  call void @tail(i32 %m), !dbg !79
  ret void
}

; The loop keeps the second half of p and an element of a in registers.
; PROMOTE-LABEL: @promote(
; PROMOTE:         #dbg_value(ptr %[[P:.*]], ![[VP:[0-9]+]], !DIExpression(DW_OP_deref),
; PROMOTE-NEXT:    #dbg_value(ptr %[[A:.*]], ![[VA:[0-9]+]], !DIExpression(DW_OP_deref),
; PROMOTE:         #dbg_value(i32 poison, ![[VB:[0-9]+]], !DIExpression(),
; PROMOTE-NEXT:    #dbg_value(i32 poison, ![[VA]], !DIExpression(),
; PROMOTE-NEXT:    load i32
; PROMOTE-NEXT:    %[[H:.*]] = load i32
; PROMOTE-NEXT:    #dbg_value(i32 %[[H]], ![[VP]], !DIExpression(DW_OP_LLVM_fragment, 32, 32),
; PROMOTE-NEXT:    br label
; PROMOTE:         %[[V:.*]] = phi i32 [ %[[H]], {{.*}} ], [ %[[V2:.*]], {{.*}} ]
; PROMOTE:         #dbg_value(i32 %[[V]], ![[VP]], !DIExpression(DW_OP_LLVM_fragment, 32, 32),
; PROMOTE-NEXT:    %[[V2]] = add
; PROMOTE-NEXT:    #dbg_value(i32 %[[V2]], ![[VP]], !DIExpression(DW_OP_LLVM_fragment, 32, 32),
; PROMOTE:         #dbg_value(ptr %[[A]], ![[VB]], !DIExpression(DW_OP_deref),
; PROMOTE-NEXT:    #dbg_value(i32 poison, ![[VB]], !DIExpression(),
; PROMOTE:         store i32 %[[V2]],
; PROMOTE-NEXT:    #dbg_value(ptr %[[P]], ![[VP]], !DIExpression(DW_OP_plus_uconst, 4, DW_OP_deref, DW_OP_LLVM_fragment, 32, 32),
; PROMOTE-NEXT:    store i32
; PROMOTE-NEXT:    #dbg_value(ptr %[[A]], ![[VB]], !DIExpression(DW_OP_deref),
; PROMOTE-NEXT:    #dbg_value(ptr %[[A]], ![[VA]], !DIExpression(DW_OP_deref),
; PROMOTE-NEXT:    call
define void @promote(i32 %n, i64 %i) !dbg !85 {
entry:
  %p = alloca i64
  %a = alloca [2 x i32]
    #dbg_declare(ptr %p, !87, !DIExpression(), !86)
    #dbg_declare(ptr %a, !88, !DIExpression(), !86)
  store i64 0, ptr %p
  store i64 0, ptr %a
  %h = getelementptr i8, ptr %p, i64 4
  %e = getelementptr i32, ptr %a, i64 %i
  br label %loop
loop:
  %j = phi i32 [ 0, %entry ], [ %j2, %loop ]
  %v = load i32, ptr %h
  %v2 = add i32 %v, %j
  store i32 %v2, ptr %h
  %w = load i32, ptr %e
  %w2 = add i32 %w, %v2
  store i32 %w2, ptr %e
    #dbg_declare(ptr %a, !95, !DIExpression(), !86)
  %j2 = add i32 %j, 1
  %c = icmp ult i32 %j2, %n
  br i1 %c, label %loop, label %exit
exit:
  call void @use_ptr(ptr %p)
  call void @use_ptr(ptr %a)
  ret void
}

; SROA promotes the first half of %p. The second half stays in memory, and its record refers to the new alloca.
; SROA-LABEL: @half(
; SROA-NEXT:    %[[SLOT:.*]] = alloca [4 x i8]
; SROA-NEXT:    #dbg_value(ptr %[[SLOT]], ![[P:[0-9]+]], !DIExpression(DW_OP_deref, DW_OP_LLVM_fragment, 32, 32),
; SROA-NEXT:    #dbg_value(i32 1, ![[P]], !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; SROA:         call void @llvm.memset
define i32 @half(i32 %n, i8 %b) !dbg !89 {
entry:
  %p = alloca i64
    #dbg_declare(ptr %p, !91, !DIExpression(), !90)
  %h = getelementptr i8, ptr %p, i64 4
  store i32 1, ptr %p
  br label %loop
loop:
  %j = phi i32 [ 0, %entry ], [ %j2, %loop ]
  %v = load i32, ptr %p
  %v2 = add i32 %v, %j
  store i32 %v2, ptr %p
  %j2 = add i32 %j, 1
  %c = icmp ult i32 %j2, %n
  br i1 %c, label %loop, label %exit
exit:
  call void @llvm.memset.p0.i64(ptr %h, i8 %b, i64 4, i1 false)
  %w = load i32, ptr %h
  ret i32 %w
}

; The variable is a reference to %a and later to the element behind it, so a store to %a does not always change it.
; SROA-LABEL: @reference(
; SROA-NOT:     #dbg_value(i32 %
; SROA:         ret void
; PROMOTE-LABEL: @reference(
; PROMOTE:         #dbg_value(ptr %[[A:.*]], ![[R:[0-9]+]], !DIExpression(DW_OP_deref),
; PROMOTE:         #dbg_value(i32 poison, ![[R]], !DIExpression(),
; PROMOTE-NOT:     #dbg_value
; PROMOTE:         #dbg_value(i32 poison, ![[R]], !DIExpression(),
; PROMOTE-NEXT:    call void @use(i32 1)
; PROMOTE-NEXT:    #dbg_value(ptr %[[A]], ![[R]], !DIExpression(DW_OP_plus_uconst, 4, DW_OP_deref),
define void @reference(i32 %n, i32 %x) !dbg !92 {
entry:
  %a = alloca [2 x i32]
  %e = getelementptr i32, ptr %a, i64 1
  store i32 %x, ptr %a
  store i32 %n, ptr %e
    #dbg_value(ptr %a, !94, !DIExpression(DW_OP_deref), !93)
  br label %loop
loop:
  %j = phi i32 [ 0, %entry ], [ %j2, %loop ]
  %v = load i32, ptr %a
  %v2 = add i32 %v, %j
  store i32 %v2, ptr %a
  %j2 = add i32 %j, 1
  %c = icmp ult i32 %j2, %n
  br i1 %c, label %loop, label %exit
exit:
  call void @use(i32 1)
    #dbg_value(ptr %a, !94, !DIExpression(DW_OP_plus_uconst, 4, DW_OP_deref), !93)
  %w = load i32, ptr %a
  call void @use(i32 %w)
  ret void
}

; The address of a slot that is gone is not known, nor a part of an integer.
; SROA-LABEL: @slots(
; SROA-NEXT:    #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; SROA-NEXT:    #dbg_value(ptr %3, !{{[0-9]+}}, !DIExpression(DW_OP_deref),
; SROA-NEXT:    #dbg_value(i32 7, !{{[0-9]+}}, !DIExpression(),
; SROA-NEXT:    #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; SROA-NEXT:    #dbg_value(i32 %1, ![[V:[0-9]+]], !DIExpression(),
; SROA:         #dbg_value(i32 1, ![[V]], !DIExpression(),
; SROA:         %[[PHI:.*]] = phi i32
; SROA-NEXT:    #dbg_value(i32 %[[PHI]], ![[V]], !DIExpression(),
define i32 @slots(i1 %c, i32 %x, i64 %y, ptr %p) !dbg !20 {
entry:
  %v = alloca i32
  %r = alloca ptr
  %dead = alloca i32
  %pair = alloca i64
    #dbg_declare(ptr %v, !22, !DIExpression(), !21)
    #dbg_declare(ptr %r, !23, !DIExpression(DW_OP_deref), !21)
    #dbg_declare(ptr %dead, !24, !DIExpression(), !21)
    #dbg_declare(ptr %pair, !25, !DIExpression(DW_OP_plus_uconst, 4), !21)
    #dbg_value(ptr %v, !26, !DIExpression(), !21)
  store ptr %p, ptr %r
  store i32 7, ptr %dead
  store i64 %y, ptr %pair
  store i32 %x, ptr %v
  br i1 %c, label %then, label %join
then:
  store i32 1, ptr %v
  br label %join
join:
  %l = load i32, ptr %v
  %q = load ptr, ptr %r
  %z = load i64, ptr %pair
  store i64 %z, ptr %q
  ret i32 %l
}

; The records of the phi follow the landing pad.
; SROA-LABEL: @pad(
; SROA:         %[[V:.*]] = phi i32
; SROA-NEXT:    landingpad
; SROA-NEXT:            cleanup
; SROA-NEXT:    #dbg_value(i32 %[[V]],
; SROA-NEXT:    #dbg_value(i32 7,
; SROA-NEXT:    call void @use(i32 %[[V]])
define void @pad(i32 %x) personality ptr null !dbg !81 {
  %v = alloca i32
    #dbg_declare(ptr %v, !83, !DIExpression(), !82)
  store i32 1, ptr %v
  invoke void @use(i32 1) to label %next unwind label %pad
next:
  store i32 %x, ptr %v
  invoke void @use(i32 2) to label %exit unwind label %pad
pad:
  %l = landingpad { ptr, i32 } cleanup
    #dbg_value(i32 7, !84, !DIExpression(), !82)
  %w = load i32, ptr %v
  call void @use(i32 %w)
  resume { ptr, i32 } %l
exit:
  ret void
}

; The variable t is in the bytes that stay in memory.
; SROA-LABEL: @parts(
; SROA-NEXT:    %[[SLOT:.*]] = alloca [8 x i8]
; SROA-NEXT:    #dbg_declare(ptr %[[SLOT]], !{{[0-9]+}}, !DIExpression(),
; SROA-NEXT:    #dbg_value(i32 poison, ![[S:[0-9]+]], !DIExpression(DW_OP_LLVM_fragment, 0, 64),
; SROA-NEXT:    #dbg_value(i32 poison, ![[H:[0-9]+]], !DIExpression(),
; SROA-NEXT:    #dbg_value(i32 poison, ![[I:[0-9]+]], !DIExpression(),
; SROA-NEXT:    #dbg_value(i32 poison, ![[S]], !DIExpression(DW_OP_LLVM_fragment, 64, 64),
; SROA-NEXT:    #dbg_value(i32 poison, ![[H]], !DIExpression(),
; SROA-NEXT:    #dbg_value(i64 %0, ![[I]], !DIExpression(DW_OP_plus_uconst, 4, DW_OP_deref),
; SROA-NEXT:    #dbg_value(i64 %0, ![[S]], !DIExpression(DW_OP_LLVM_fragment, 64, 64),
; SROA-NEXT:    call void @llvm.memset
; IC-LABEL: @parts(
; IC:           #dbg_declare(ptr %{{.*}}, !{{[0-9]+}}, !DIExpression(DW_OP_plus_uconst, 16),
define void @parts(i64 %x, i8 %b, ptr %out) !dbg !27 {
  %s = alloca [24 x i8]
  %second = getelementptr i8, ptr %s, i64 8
  %third = getelementptr i8, ptr %s, i64 16
    #dbg_declare(ptr %s, !29, !DIExpression(), !28)
    #dbg_declare(ptr %s, !30, !DIExpression(DW_OP_plus_uconst, 16), !28)
    #dbg_declare(ptr %s, !31, !DIExpression(DW_OP_plus_uconst, 8, DW_OP_deref, DW_OP_plus_uconst, 4), !28)
    #dbg_declare(ptr %s, !32, !DIExpression(DW_OP_plus_uconst, 12), !28)
  call void @llvm.memset.p0.i64(ptr %s, i8 0, i64 16, i1 false)
  store i64 %x, ptr %second
  call void @llvm.memset.p0.i64(ptr %third, i8 %b, i64 8, i1 false)
  %l = load i64, ptr %third
  store i64 %l, ptr %out
  ret void
}

; w has more bits than its value, and the expression of u is not understood.
; IC-LABEL: @salvage(
; IC-NEXT:    #dbg_value(i32 %0, !{{[0-9]+}}, !DIExpression(DW_OP_plus_uconst, 5, DW_OP_stack_value),
; IC-NEXT:    #dbg_value(i32 %0, !{{[0-9]+}}, !DIExpression(DW_OP_constu, 2, DW_OP_minus, DW_OP_stack_value),
; IC-NEXT:    #dbg_value(ptr %2, !{{[0-9]+}}, !DIExpression(DW_OP_plus_uconst, 16, DW_OP_deref),
; IC-NEXT:    #dbg_value(i64 %1, !{{[0-9]+}}, !DIExpression(),
; IC-NEXT:    #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; IC-NEXT:    #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; IC-NEXT:    #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; IC-NEXT:    call
define void @salvage(i32 %x, i64 %y, ptr %p) !dbg !33 {
  %a = add i32 %x, 5
    #dbg_value(i32 %a, !35, !DIExpression(), !34)
  %b = sub i32 %a, 7
    #dbg_value(i32 %b, !36, !DIExpression(), !34)
  %g = getelementptr [4 x i8], ptr %p, i64 4
    #dbg_value(ptr %g, !37, !DIExpression(DW_OP_deref), !34)
  %t = trunc i64 %y to i32
    #dbg_value(i32 %t, !38, !DIExpression(), !34)
  %m = mul i32 %x, %x
    #dbg_value(i32 %m, !39, !DIExpression(), !34)
    #dbg_value(i32 %x, !40, !DIExpression(), !34)
    #dbg_value(i32 %x, !41, !DIExpression(DW_OP_constu, 2, DW_OP_mul, DW_OP_stack_value), !34)
  call void @use(i32 0)
  ret void
}

; CFG-LABEL: @merge(
; CFG-NEXT:     call void @use(i32 1)
; CFG-NEXT:     #dbg_value(i32 1, ![[V:[0-9]+]], !DIExpression(),
; CFG-NEXT:     #dbg_value(i32 %0, ![[V]], !DIExpression(),
; CFG-NEXT:     #dbg_label(
; CFG-NEXT:     call void @use(i32 2)
; The record before a branch on a phi moves to the last predecessor.
; CFG:          call void @use(i32 3)
; CFG-NEXT:     #dbg_value(i32 3, ![[V]], !DIExpression(),
define void @merge(i32 %x) !dbg !42 {
  call void @use(i32 1)
    #dbg_value(i32 1, !44, !DIExpression(), !43)
  br label %next
next:
    #dbg_value(i32 %x, !44, !DIExpression(), !43)
    #dbg_label(!45, !43)
  call void @use(i32 2)
  %c = icmp eq i32 %x, 1
  br i1 %c, label %compare, label %join
compare:
  %d = call i1 @cond()
  call void @use(i32 3)
  br label %join
join:
  %p = phi i1 [ false, %next ], [ %d, %compare ]
    #dbg_value(i32 3, !44, !DIExpression(), !43)
  br i1 %p, label %then, label %exit
then:
  call void @use(i32 4)
  br label %exit
exit:
  ret void
}

; ROTATE-LABEL: @rotate(
; ROTATE-NEXT:    #dbg_value(i32 0, ![[I:[0-9]+]], !DIExpression(),
; ROTATE-NEXT:    #dbg_value(i32 0, ![[H:[0-9]+]], !DIExpression(),
; ROTATE-NEXT:    %[[SQUARE:.*]] = mul
; ROTATE-NEXT:    #dbg_value(i32 %[[SQUARE]], !{{[0-9]+}}, !DIExpression(),
; ROTATE:         %[[PHI:.*]] = phi i32
; ROTATE-NEXT:    #dbg_value(i32 %[[PHI]], ![[I]], !DIExpression(),
; ROTATE-NEXT:    %[[HALF:.*]] = lshr i32 %[[PHI]], 1
; ROTATE-NEXT:    #dbg_value(i32 %[[HALF]], ![[H]], !DIExpression(),
; Both predecessors of the body have the value of i, so its new phi gets a record.
; ROTATE:         %[[BODY:.*]] = phi i32 [ 0, {{.*}} ], [ %[[PHI]], {{.*}} ]
; ROTATE-NEXT:    #dbg_value(i32 %[[BODY]], ![[I]], !DIExpression(),
; ROTATE-NEXT:    call
; The exit has no phi for %quarter, and gets none for its record.
; ROTATE:         add i32 %{{.*}}, 3
; ROTATE:         %[[EXIT:.*]] = phi i32
; ROTATE-NEXT:    #dbg_value(i32 %[[EXIT]], !{{[0-9]+}}, !DIExpression(),
; ROTATE-NEXT:    #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; ROTATE-NEXT:    #dbg_value(i32 %[[EXIT]], ![[H]], !DIExpression(),
; ROTATE-NEXT:    call void @use(i32 9)
define i32 @rotate(i32 %n) !dbg !46 {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %next, %body ]
    #dbg_value(i32 %i, !48, !DIExpression(), !47)
  %half = lshr i32 %i, 1
    #dbg_value(i32 %half, !49, !DIExpression(), !47)
  %quarter = lshr i32 %i, 2
  %square = mul i32 %n, %n
    #dbg_value(i32 %square, !50, !DIExpression(), !47)
  %c = icmp ult i32 %half, %square
  br i1 %c, label %body, label %exit
body:
  call void @use(i32 %quarter)
  %next = add i32 %i, 3
  br label %header
exit:
    #dbg_value(i32 %half, !51, !DIExpression(), !47)
    #dbg_value(i32 %quarter, !52, !DIExpression(), !47)
  call void @use(i32 9)
  ret i32 %half
}

; In the body, only v gets a record of the new phi: the body changes w, and the header changes a part of u. The exit has
; its own record of v.
; ROTATE-LABEL: @one_way(
; ROTATE:         phi i32
; ROTATE-NEXT:    #dbg_value(i32 %{{.*}}, ![[V:[0-9]+]], !DIExpression(),
; ROTATE:         %[[Y:.*]] = phi i32
; ROTATE-NEXT:    #dbg_value(i32 1, !{{[0-9]+}}, !DIExpression(),
; ROTATE-NEXT:    #dbg_value(i32 %[[Y]], ![[V]], !DIExpression(),
; ROTATE-NEXT:    call
; ROTATE:         phi i32
; ROTATE-NEXT:    #dbg_value(i32 7, ![[V]], !DIExpression(),
; ROTATE-NEXT:    ret
; The record of v follows the add that computes its value.
; IC-LABEL: @one_way(
; IC:             %[[Y:.*]] = phi i32
; IC-NEXT:        %[[SUM:.*]] = add i32 %[[Y]], 1
; IC-NEXT:        #dbg_value(i32 %[[SUM]], !{{[0-9]+}}, !DIExpression(),
define i32 @one_way(i32 %n, i32 %x) !dbg !96 {
entry:
  %a = add i32 %x, 1
    #dbg_value(i32 %a, !98, !DIExpression(), !97)
  br label %header
header:
  %y = phi i32 [ %a, %entry ], [ %b, %body ]
    #dbg_value(i32 %y, !99, !DIExpression(), !97)
    #dbg_value(i32 %y, !100, !DIExpression(), !97)
  %c = icmp ult i32 %y, %n
    #dbg_value(i16 1, !100, !DIExpression(DW_OP_LLVM_fragment, 0, 16), !97)
  br i1 %c, label %body, label %exit
body:
    #dbg_value(i32 1, !98, !DIExpression(), !97)
  call void @use(i32 %y)
  %z = mul i32 %y, %n
  %b = add i32 %z, 1
  br label %header
exit:
    #dbg_value(i32 7, !99, !DIExpression(), !97)
  ret i32 %y
}

; v changes on one path to the first phi, so neither this phi nor the second one gets a record.
; THREAD-LABEL: @rounds(
; THREAD:         #dbg_value(i32 7, ![[V:[0-9]+]], !DIExpression(),
; THREAD:         phi i32
; THREAD-NEXT:    call i1 @cond
; THREAD:         phi i32
; THREAD-NEXT:    call void @use
define void @rounds(i32 %n, i1 %c, i1 %d) !dbg !101 {
entry:
  br i1 %c, label %one, label %test
one:
  call void @use(i32 1)
  br label %test
test:
  %p = phi i32 [ 1, %one ], [ %n, %entry ]
  %x = add i32 %p, 3
    #dbg_value(i32 %x, !103, !DIExpression(), !102)
  %t = icmp eq i32 %p, 1
  br i1 %t, label %join, label %other
other:
  br i1 %d, label %change, label %exit
change:
  call void @use(i32 2)
    #dbg_value(i32 7, !103, !DIExpression(), !102)
  br label %join
join:
  %e = call i1 @cond()
  br i1 %e, label %late, label %exit
late:
  ret void
exit:
  call void @use(i32 %x)
  ret void
}

; UNROLL-LABEL: @unroll(
; UNROLL:         #dbg_value(i32 0, ![[I:[0-9]+]], !DIExpression(),
; UNROLL-NEXT:    #dbg_value(ptr %0, ![[Q:[0-9]+]], !DIExpression(),
; UNROLL-NEXT:    call void @use(i32 0)
; UNROLL-NEXT:    #dbg_value(i32 1, ![[N:[0-9]+]], !DIExpression(),
; UNROLL:         #dbg_value(i32 1, ![[I]], !DIExpression(),
; UNROLL-NEXT:    #dbg_value(ptr %0, ![[Q]], !DIExpression(DW_OP_plus_uconst, 4, DW_OP_stack_value),
; UNROLL-NEXT:    call void @use(i32 1)
; UNROLL-NEXT:    #dbg_value(i32 2, ![[N]], !DIExpression(),
define void @unroll(ptr %p) !dbg !53 {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %next, %loop ]
    #dbg_value(i32 %i, !55, !DIExpression(), !54)
  %ext = zext i32 %i to i64
  %q = getelementptr [4 x i8], ptr %p, i64 %ext
    #dbg_value(ptr %q, !57, !DIExpression(), !54)
  call void @use(i32 %i)
  %next = add i32 %i, 1
    #dbg_value(i32 %next, !56, !DIExpression(), !54)
  %c = icmp ult i32 %next, 2
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; THREAD-LABEL: @thread(
; THREAD:         #dbg_value(i32 6, ![[V:[0-9]+]], !DIExpression(),
; THREAD-NEXT:    call void @use(i32 6)
; THREAD-NEXT:    ret void
; THREAD:         #dbg_value(i32 5, ![[V]], !DIExpression(),
; THREAD-NEXT:    #dbg_value(i32 6, ![[W:[0-9]+]], !DIExpression(),
; THREAD-NEXT:    call void @use(i32 6)
; THREAD:         %[[X:.*]] = phi i32 [ %1,
; THREAD-NEXT:    #dbg_value(i32 %[[X]], ![[V]], !DIExpression(),
; THREAD-NEXT:    %[[SUM:.*]] = add i32 %[[X]], 1
; THREAD-NEXT:    #dbg_value(i32 %[[SUM]], ![[W]], !DIExpression(),
define void @thread(i1 %c, i32 %x) !dbg !58 {
entry:
  br i1 %c, label %a, label %b
a:
  call void @use(i32 1)
  br label %join
b:
  call void @use(i32 2)
  br label %join
join:
  %k = phi i1 [ true, %a ], [ false, %b ]
  %v = phi i32 [ 5, %a ], [ %x, %b ]
    #dbg_value(i32 %v, !60, !DIExpression(), !59)
  %w = add i32 %v, 1
    #dbg_value(i32 %w, !61, !DIExpression(), !59)
  call void @use(i32 %w)
  br i1 %k, label %d, label %e
d:
    #dbg_value(i32 %w, !60, !DIExpression(), !59)
  call void @use(i32 %w)
  ret void
e:
  call void @use(i32 3)
  call void @use(i32 %w)
  ret void
}

; WIDEN-LABEL: @widen(
; WIDEN:         %[[I:.*]] = phi i64
; WIDEN-NEXT:    #dbg_value(i64 %[[I]], !{{[0-9]+}}, !DIExpression(),
define void @widen(ptr %p, i32 %n) !dbg !62 {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %next, %loop ]
    #dbg_value(i32 %i, !64, !DIExpression(), !63)
  %ext = sext i32 %i to i64
  %q = getelementptr i8, ptr %p, i64 %ext
  store i8 0, ptr %q
  %next = add nsw i32 %i, 1
  %c = icmp slt i32 %next, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; The last record is not dominated by its value.
; IC-LABEL: @callee(
; IC:           #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; IC-NEXT:      ret i32
define internal i32 @callee(i32 %x, i1 %c) !dbg !65 {
    #dbg_value(i32 %x, !67, !DIExpression(), !66)
  br i1 %c, label %a, label %b
a:
  %l = load i32, ptr @g
    #dbg_value(i32 %l, !67, !DIExpression(), !66)
  br label %b
b:
  %y = phi i32 [ %l, %a ], [ %x, %0 ]
    #dbg_value(i32 %y, !68, !DIExpression(), !66)
    #dbg_value(i32 %l, !69, !DIExpression(), !66)
  ret i32 %y
}

; Calls copy the records of the second variable, but not of the first, which never has a value.
define internal i32 @straight(i32 %x) !dbg !70 {
    #dbg_value(i32 poison, !164, !DIExpression(), !163)
    #dbg_value(i32 poison, !165, !DIExpression(), !163)
    #dbg_label(!166, !163)
  %y = add i32 %x, 1, !dbg !163
    #dbg_value(i32 %y, !165, !DIExpression(), !163)
  ret i32 %y
}

; The blocks of the last call come first.
; INLINE-LABEL: @inlined(
; INLINE-NEXT:    #dbg_value(i32 %0, ![[X:[0-9]+]], !DIExpression(), ![[AT1:[0-9]+]])
; INLINE:         %[[L:.*]] = load i32, ptr @g
; INLINE-NEXT:    #dbg_value(i32 %[[L]], ![[X]], !DIExpression(), ![[AT2:[0-9]+]])
; INLINE:         %[[PHI:.*]] = phi i32 [ %[[L]], %{{.*}} ]
; INLINE-NEXT:    #dbg_value(i32 %[[PHI]], ![[Y:[0-9]+]], !DIExpression(), ![[AT2]])
; INLINE-NEXT:    #dbg_value(i32 %[[L]], ![[LV:[0-9]+]], !DIExpression(), ![[AT2]])
; INLINE:         #dbg_value(i32 %[[RESULT:.*]], !{{[0-9]+}}, !DIExpression(), ![[LOC:[0-9]+]])
; INLINE-NEXT:    #dbg_value(i32 poison, ![[LATE:[0-9]+]], !DIExpression(), ![[AT3:[0-9]+]])
; INLINE-NEXT:    #dbg_label(!{{[0-9]+}}, ![[AT3]])
; INLINE-NEXT:    %[[SUM:.*]] = add i32 %0, 1
; INLINE-NEXT:    #dbg_value(i32 %[[SUM]], ![[LATE]], !DIExpression(), ![[AT3]])
; INLINE-NEXT:    #dbg_value(i32 %[[SUM]], !{{[0-9]+}}, !DIExpression(), ![[LOC]])
; INLINE-NEXT:    #dbg_value(i32 %[[RESULT]], ![[X]], !DIExpression(), ![[AT2]])
; INLINE:         %[[RESULT]] = phi i32 [ %0, %{{.*}} ]
; INLINE-NEXT:    #dbg_value(i32 %[[RESULT]], ![[Y]], !DIExpression(), ![[AT1]])
; INLINE-NEXT:    #dbg_value(i32 poison, ![[LV]], !DIExpression(), ![[AT1]])
define i32 @inlined(i32 %a) !dbg !72 {
  %r = call i32 @callee(i32 %a, i1 false), !dbg !73
    #dbg_value(i32 %r, !74, !DIExpression(), !73)
  %o = call i32 @straight(i32 %a), !dbg !73
    #dbg_value(i32 %o, !75, !DIExpression(), !73)
  %s = call i32 @callee(i32 %r, i1 true), !dbg !73
  ret i32 %s
}

; Calls do not copy the records of @without_code: no op is in it. Only an op of @straight is in @forward.
define internal void @without_code(i32 %x) !dbg !175 {
    #dbg_value(i32 %x, !177, !DIExpression(), !176)
    #dbg_label(!178, !176)
  ret void, !dbg !176
}
define internal i32 @forward(i32 %x) !dbg !179 {
    #dbg_value(i32 %x, !181, !DIExpression(), !180)
  call void @without_code(i32 %x), !dbg !180
  %y = call i32 @straight(i32 %x), !dbg !180
  ret i32 %y, !dbg !180
}
define internal i32 @forward_again(i32 %x) !dbg !182 {
  %y = call i32 @forward(i32 %x), !dbg !183
  ret i32 %y, !dbg !183
}

; INLINE-LABEL: @calls_without_code(
; INLINE-NEXT:    #dbg_value(i32 %0, ![[FORWARDED:[0-9]+]], !DIExpression(),
; INLINE-NEXT:    #dbg_value(i32 poison,
; INLINE-NEXT:    #dbg_label(
; INLINE-NEXT:    add i32 %0, 1
; INLINE-NEXT:    #dbg_value(i32 %{{.*}}, !{{[0-9]+}}, !DIExpression(),
; INLINE-NEXT:    ret i32
define i32 @calls_without_code(i32 %a) !dbg !184 {
  %r = call i32 @forward_again(i32 %a), !dbg !185
  ret i32 %r, !dbg !185
}

; Without a location, the call cannot be the place of an inlined variable.
; INLINE-LABEL: @no_location(
; INLINE-NOT:     #dbg_value
; INLINE:       }
; INLINE-DAG:   ![[AT1]] = !DILocation(line: 1, scope: !{{[0-9]+}}, inlinedAt: !{{[0-9]+}})
; INLINE-DAG:   ![[AT2]] = !DILocation(line: 1, scope: !{{[0-9]+}}, inlinedAt: !{{[0-9]+}})
; INLINE-DAG:   ![[LOC]] = !DILocation(line: 1, scope: !{{[0-9]+}})
; INLINE-DAG:   ![[FORWARDED]] = !DILocalVariable(name: "forwarded"
define i32 @no_location(i32 %a) {
  %r = call i32 @callee(i32 %a, i1 false)
  ret i32 %r
}

; The exit gets a record of x without a value, as x changes in the loop, and one of y with the argument, which y has at
; the end of each iteration. The exit has its own records of z and of a part of y.
; DELETE-LABEL: @dead_loop(
; DELETE-NEXT:    #dbg_value(i32 0, ![[X:[0-9]+]], !DIExpression(),
; DELETE-NEXT:    #dbg_value(i32 1, ![[Y:[0-9]+]], !DIExpression(),
; DELETE-NEXT:    #dbg_value(i32 1, ![[Z:[0-9]+]], !DIExpression(),
; DELETE-NEXT:    br
; DELETE:         #dbg_value(i32 %{{.*}}, ![[Y]], !DIExpression(),
; DELETE-NEXT:    #dbg_value(i32 poison, ![[X]], !DIExpression(),
; DELETE-NEXT:    #dbg_value(i32 2, ![[Z]], !DIExpression(),
; DELETE-NEXT:    #dbg_value(i16 7, ![[Y]], !DIExpression(DW_OP_LLVM_fragment, 0, 16),
; DELETE-NEXT:    call
define i32 @dead_loop(i32 %n, i32 %x) !dbg !104 {
entry:
    #dbg_value(i32 0, !106, !DIExpression(), !105)
    #dbg_value(i32 1, !107, !DIExpression(), !105)
    #dbg_value(i32 1, !108, !DIExpression(), !105)
  br label %body
body:
  %i = phi i32 [ 0, %entry ], [ %next, %body ]
    #dbg_value(i32 %i, !106, !DIExpression(), !105)
    #dbg_value(i32 %i, !107, !DIExpression(), !105)
    #dbg_value(i32 %x, !107, !DIExpression(), !105)
    #dbg_value(i32 %i, !108, !DIExpression(), !105)
  %next = add nuw nsw i32 %i, 1
  %c = icmp ult i32 %next, 100
  br i1 %c, label %body, label %exit
exit:
    #dbg_value(i32 2, !108, !DIExpression(), !105)
    #dbg_value(i16 7, !107, !DIExpression(DW_OP_LLVM_fragment, 0, 16), !105)
  call void @use(i32 1)
  ret i32 %n
}

; The erased block has a phi for y, whose operands go to the phi of its successor. x has different values on the two
; paths.
; CFG-LABEL: @empty_block(
; CFG:         %[[PHI:.*]] = phi i32 [ 1, {{.*}} ], [ 7, {{.*}} ], [ %{{.*}}, {{.*}} ]
; CFG-NEXT:    #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    #dbg_value(i32 %[[PHI]], !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    call
define i32 @empty_block(i1 %c, i1 %d, i32 %x) !dbg !109 {
entry:
    #dbg_value(i32 5, !111, !DIExpression(), !110)
  br i1 %c, label %left, label %right
left:
  call void @use(i32 1)
  br i1 %d, label %empty, label %other
right:
  call void @use(i32 2)
  br i1 %d, label %empty, label %other
empty:
  %p = phi i32 [ 1, %left ], [ %x, %right ]
    #dbg_value(i32 %p, !112, !DIExpression(), !110)
    #dbg_value(i32 %p, !111, !DIExpression(), !110)
  br label %end
other:
  call void @use(i32 3)
    #dbg_value(i32 7, !112, !DIExpression(), !110)
  br label %end
end:
  %q = phi i32 [ %p, %empty ], [ 7, %other ]
  call void @use(i32 %q)
  ret i32 %q
}

; The folded block changes x and y. The successor has a phi for x, which becomes a select, but none for y.
; CFG-LABEL: @select(
; CFG:         %[[SELECT:.*]] = select
; CFG-NEXT:    #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    #dbg_value(i32 %[[SELECT]], !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    call
define i32 @select(i1 %c, i32 %x) !dbg !114 {
entry:
    #dbg_value(i32 5, !116, !DIExpression(), !115)
    #dbg_value(i32 5, !117, !DIExpression(), !115)
  br i1 %c, label %then, label %end
then:
  %y = add i32 %x, 1
    #dbg_value(i32 %y, !116, !DIExpression(), !115)
    #dbg_value(i32 %x, !117, !DIExpression(), !115)
  br label %end
end:
  %q = phi i32 [ %y, %then ], [ 5, %entry ]
  call void @use(i32 %q)
  ret i32 %q
}

; CFG-LABEL: @constant_way(
; CFG:         %[[PHI:.*]] = phi i32
; CFG-NEXT:    #dbg_value(i32 %[[PHI]], !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    call void @use(i32 %[[PHI]])
; CFG-NEXT:    ret i32 0
define i32 @constant_way(i1 %c, i1 %d) !dbg !119 {
entry:
  br i1 %c, label %left, label %right
left:
  call void @use(i32 1)
  br label %test
right:
  call void @use(i32 2)
  br i1 %d, label %test, label %no
test:
  %p = phi i1 [ true, %left ], [ %c, %right ]
  %q = phi i32 [ 1, %left ], [ 2, %right ]
    #dbg_value(i32 %q, !121, !DIExpression(), !120)
  br i1 %p, label %yes, label %no
yes:
  call void @use(i32 %q)
  ret i32 0
no:
  ret i32 1
}

; The copy of the block has the label. Its successors get a record of the variable, but not of the label.
; CFG-LABEL: @copied_branch(
; CFG:         %[[PHI:.*]] = phi i32
; CFG-NEXT:    #dbg_value(i32 %[[PHI]], !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    call void @use(i32 %[[PHI]])
; CFG-NEXT:    ret i32 0
; CFG:         %[[PHI:.*]] = phi i32
; CFG-NEXT:    #dbg_value(i32 %[[PHI]], !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    call void @use(i32 %[[PHI]])
; CFG-NEXT:    ret i32 1
define i32 @copied_branch(i1 %c, i1 %d) !dbg !124 {
entry:
  br i1 %c, label %left, label %right
left:
  call void @use(i32 1)
  br label %test
right:
  call void @use(i32 2)
  br label %test
test:
  %p = phi i1 [ %d, %left ], [ %c, %right ]
  %q = phi i32 [ 1, %left ], [ 2, %right ]
    #dbg_value(i32 %q, !126, !DIExpression(), !125)
    #dbg_label(!154, !125)
  br i1 %p, label %yes, label %no
yes:
  call void @use(i32 %q)
  ret i32 0
no:
  call void @use(i32 %q)
  ret i32 1
}

; The store of 5 is erased, as 5 becomes an operand of the select. y begins in the middle of the stored bytes, so it has
; no value.
; CFG-LABEL: @earlier_store(
; CFG:         #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    #dbg_value(i32 5, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; CFG-NEXT:    #dbg_value(i64 6, !{{[0-9]+}}, !DIExpression(),
; CFG-NEXT:    %[[Y:.*]] = add i32 %1, 1
; CFG-NEXT:    %[[SEL:.*]] = select i1 %0, i32 %[[Y]], i32 5
; CFG-NEXT:    store i32 %[[SEL]]
define void @earlier_store(i1 %c, i32 %x) !dbg !149 {
  %s = alloca i64
    #dbg_declare(ptr %s, !152, !DIExpression(DW_OP_plus_uconst, 2), !150)
    #dbg_declare(ptr %s, !151, !DIExpression(), !150)
  call void @use_ptr(ptr %s)
  store i32 5, ptr %s
    #dbg_value(i64 6, !151, !DIExpression(), !150)
  %y = add i32 %x, 1
  br i1 %c, label %then, label %end
then:
  store i32 %y, ptr %s
  br label %end
end:
  call void @use_ptr(ptr %s)
  ret void
}

; The records in memory behind the first store hold only because of this store, so the records of the lost store follow
; them.
; CFG-LABEL: @store_with_record(
; CFG:         call void @use_ptr(
; CFG-NEXT:    #dbg_value(i32 %1, ![[X:[0-9]+]], !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; CFG-NEXT:    #dbg_value(ptr %{{.*}}, ![[X]], !DIExpression(DW_OP_deref),
; CFG-NEXT:    #dbg_value(i32 poison, ![[X]], !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; CFG-NEXT:    #dbg_value(ptr %{{.*}}, ![[Z:[0-9]+]], !DIExpression(DW_OP_plus_uconst, 4, DW_OP_deref),
; CFG-NEXT:    #dbg_declare(ptr %{{.*}}, ![[D:[0-9]+]], !DIExpression(),
; CFG-NEXT:    #dbg_value(i32 5, ![[D]], !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; CFG-NEXT:    %[[Y:.*]] = add i32 %1, 1
define void @store_with_record(i1 %c, i32 %x) !dbg !170 {
  %s = alloca i64
  call void @use_ptr(ptr %s)
  store i32 5, ptr %s
    #dbg_value(i32 %x, !172, !DIExpression(DW_OP_LLVM_fragment, 0, 32), !171)
    #dbg_value(ptr %s, !172, !DIExpression(DW_OP_deref), !171)
    #dbg_value(ptr %s, !173, !DIExpression(DW_OP_plus_uconst, 4, DW_OP_deref), !171)
    #dbg_declare(ptr %s, !174, !DIExpression(), !171)
  %y = add i32 %x, 1
  br i1 %c, label %then, label %end
then:
  store i32 %y, ptr %s
  br label %end
end:
  call void @use_ptr(ptr %s)
  ret void
}

; The two halves of the variable are in memory at different times. The store of an i48 writes only 6 bytes.
; MEMORY-LABEL: @halves(
; MEMORY:         %[[S:.*]] = alloca i64
; MEMORY-NEXT:    %[[SECOND:.*]] = getelementptr
; MEMORY-NEXT:      #dbg_value(ptr %[[S]], !{{[0-9]+}}, !DIExpression(DW_OP_plus_uconst, 4, DW_OP_deref, DW_OP_LLVM_fragment, 32, 32),
; MEMORY-NEXT:      #dbg_value(ptr %[[S]], !{{[0-9]+}}, !DIExpression(DW_OP_deref, DW_OP_LLVM_fragment, 0, 32),
; MEMORY-NEXT:    call void @use_ptr(
; MEMORY-NEXT:      #dbg_value(i32 %0, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; MEMORY-NEXT:    call void @use(
; MEMORY-NEXT:    store i32 %1, ptr %[[SECOND]]
; MEMORY-NEXT:    store i16 0, ptr %[[S]]
; MEMORY-NEXT:      #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; MEMORY-NEXT:    store i32 %0, ptr %[[S]]
; MEMORY-NEXT:      #dbg_value(ptr %[[S]], !{{[0-9]+}}, !DIExpression(DW_OP_deref, DW_OP_LLVM_fragment, 0, 32),
; MEMORY-NEXT:      #dbg_value(i32 %1, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 32, 32),
; MEMORY-NEXT:    call void @use_ptr(
; MEMORY-NEXT:    store i48 0, ptr %[[S]]
; MEMORY-NEXT:      #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 32, 32),
; MEMORY-NEXT:    call void @llvm.memset
; MEMORY-NEXT:      #dbg_value(ptr %[[S]], !{{[0-9]+}}, !DIExpression(DW_OP_plus_uconst, 4, DW_OP_deref, DW_OP_LLVM_fragment, 32, 32),
; MEMORY-NEXT:    br label
; MEMORY:         preds =
; MEMORY-NEXT:    call void @set(
define void @halves(i32 %x, i32 %y) !dbg !129 {
  %s = alloca i64
  %second = getelementptr i8, ptr %s, i64 4
    #dbg_declare(ptr %s, !131, !DIExpression(), !130)
  call void @use_ptr(ptr %s)
    #dbg_value(i32 %x, !131, !DIExpression(DW_OP_LLVM_fragment, 0, 32), !130)
  call void @use(i32 %y)
  store i32 %y, ptr %second
  store i16 0, ptr %s
  store i32 %x, ptr %s
    #dbg_value(i32 %y, !131, !DIExpression(DW_OP_LLVM_fragment, 32, 32), !130)
  call void @use_ptr(ptr %s)
  store i48 0, ptr %s
  call void @llvm.memset.p0.i64(ptr %s, i8 0, i64 8, i1 false)
  br label %next
next:
  call void @set(ptr %s)
  ret void
}

; MEMORY-LABEL: @may_change(
; MEMORY:           #dbg_value(i32 %0, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; MEMORY-NEXT:    store i32 %0, ptr %{{.*}}
; MEMORY-NEXT:      #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; MEMORY-NEXT:      #dbg_value(i32 6, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; MEMORY-NEXT:    call void @use_ptr(
; MEMORY-NEXT:      #dbg_value(i32 5, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 32, 32),
; MEMORY-NEXT:      #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 0, 32),
; MEMORY-NEXT:      #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 32, 32),
; MEMORY-NEXT:    call void @set(
define void @may_change(i32 %x, i64 %i) !dbg !133 {
  %s = alloca [2 x i32]
  %at = getelementptr i32, ptr %s, i64 %i
    #dbg_declare(ptr %s, !135, !DIExpression(), !134)
    #dbg_value(i32 %x, !135, !DIExpression(DW_OP_LLVM_fragment, 0, 32), !134)
  store i32 %x, ptr %at
    #dbg_value(i32 6, !135, !DIExpression(DW_OP_LLVM_fragment, 0, 32), !134)
  call void @use_ptr(ptr %s)
    #dbg_value(i32 5, !135, !DIExpression(DW_OP_LLVM_fragment, 32, 32), !134)
  call void @set(ptr %s)
  ret void
}

; The size of a variable-length array is not known, so the store does not write all of it.
; MEMORY-LABEL: @unknown_length(
; MEMORY:         %[[S:.*]] = alloca i64, i64 %0
; MEMORY-NEXT:      #dbg_value(ptr %[[S]], !{{[0-9]+}}, !DIExpression(DW_OP_deref),
; MEMORY-NEXT:      #dbg_value(i32 5, !{{[0-9]+}}, !DIExpression(DW_OP_LLVM_fragment, 32, 32),
; MEMORY-NEXT:    store i32 7, ptr %[[S]]
; MEMORY-NEXT:      #dbg_value(i32 poison, !{{[0-9]+}}, !DIExpression(),
; MEMORY-NEXT:    call void @use_ptr(
define void @unknown_length(i64 %n) !dbg !137 {
  %s = alloca i64, i64 %n
    #dbg_declare(ptr %s, !139, !DIExpression(), !138)
    #dbg_value(i32 5, !139, !DIExpression(DW_OP_LLVM_fragment, 32, 32), !138)
  store i32 7, ptr %s
  call void @use_ptr(ptr %s)
  ret void
}

; The record in %then reaches the store over the back edge.
; MEMORY-LABEL: @lost_in_a_loop(
; MEMORY:         %[[S:.*]] = alloca i32
; MEMORY:         store i32 %1, ptr %[[S]]
; MEMORY-NEXT:      #dbg_value(ptr %[[S]], !{{[0-9]+}}, !DIExpression(DW_OP_deref),
; MEMORY-NEXT:    br i1
define void @lost_in_a_loop(i1 %c, i32 %x) !dbg !141 {
entry:
  %s = alloca i32
    #dbg_declare(ptr %s, !143, !DIExpression(), !142)
  br label %loop
loop:
  %d = call i1 @cond()
  br label %body
body:
  store i32 %x, ptr %s
  br i1 %c, label %then, label %latch
then:
    #dbg_value(i32 7, !143, !DIExpression(), !142)
  br label %latch
latch:
  br i1 %d, label %loop, label %end
end:
  ret void
}

; x has no value after the vector loop. In the vector loop, no variable has one.
; VECTOR-LABEL: @vectors(
; VECTOR:         #dbg_value(i64 0, ![[X:[0-9]+]],
; VECTOR-NEXT:    #dbg_value(i32 0, ![[Y:[0-9]+]],
; VECTOR:         #dbg_value(i32 5, ![[Z:[0-9]+]],
; VECTOR:         %[[SUM:.*]] = phi i32
; VECTOR-NEXT:    #dbg_value(i32 %[[SUM]], ![[Y]], !DIExpression(),
; VECTOR-NEXT:    #dbg_value(i32 5, ![[Z]], !DIExpression(),
; VECTOR-NEXT:    #dbg_value(i32 poison, ![[X]], !DIExpression(),
; VECTOR-NEXT:    ret i32 %[[SUM]]
; VECTOR:         phi <4 x i32>
; VECTOR-NEXT:    phi <4 x i32>
; VECTOR-NEXT:    phi i64
; VECTOR-NEXT:    #dbg_value(i32 poison, ![[Y]], !DIExpression(),
; VECTOR-NEXT:    #dbg_value(i32 poison, ![[Z]], !DIExpression(),
; VECTOR-NEXT:    #dbg_value(i32 poison, ![[X]], !DIExpression(),
define i32 @vectors(ptr %a, i64 %n) !dbg !158 {
entry:
    #dbg_value(i64 0, !160, !DIExpression(), !159)
    #dbg_value(i32 0, !161, !DIExpression(), !159)
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %sum = phi i32 [ 0, %entry ], [ %next, %loop ]
    #dbg_value(i64 %i, !160, !DIExpression(), !159)
    #dbg_value(i32 5, !162, !DIExpression(), !159)
    #dbg_label(!155, !159)
  %at = getelementptr inbounds i32, ptr %a, i64 %i
  %x = load i32, ptr %at
  %next = add i32 %sum, %x
    #dbg_value(i32 %next, !161, !DIExpression(), !159)
  %j = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %j, %n
  br i1 %c, label %loop, label %exit
exit:
  ret i32 %next
}

@g = global i32 0
declare void @use(i32)
declare void @use_ptr(ptr)
declare i1 @cond()
declare void @set(ptr) nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DISubroutineType(types: !{})
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = distinct !DISubprogram(name: "loop_locations", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!6 = !DILocation(line: 2, scope: !5)
!7 = distinct !{!7, !6, !8}
!8 = !DILocation(line: 3, scope: !5)
!9 = !DICompositeType(tag: DW_TAG_structure_type, name: "S", file: !1, size: 128, elements: !{})
!10 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!20 = distinct !DISubprogram(name: "slots", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!21 = !DILocation(line: 1, scope: !20)
!22 = !DILocalVariable(name: "v", scope: !20, file: !1, line: 1, type: !4)
!23 = !DILocalVariable(name: "r", scope: !20, file: !1, line: 1, type: !4)
!24 = !DILocalVariable(name: "d", scope: !20, file: !1, line: 1, type: !4)
!25 = !DILocalVariable(name: "h", scope: !20, file: !1, line: 1, type: !4)
!26 = !DILocalVariable(name: "a", scope: !20, file: !1, line: 1, type: !10)
!27 = distinct !DISubprogram(name: "parts", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!28 = !DILocation(line: 1, scope: !27)
!29 = !DILocalVariable(name: "s", scope: !27, file: !1, line: 1, type: !9)
!30 = !DILocalVariable(name: "t", scope: !27, file: !1, line: 1, type: !10)
!31 = !DILocalVariable(name: "i", scope: !27, file: !1, line: 1, type: !4)
!32 = !DILocalVariable(name: "h", scope: !27, file: !1, line: 1, type: !4)
!33 = distinct !DISubprogram(name: "salvage", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!34 = !DILocation(line: 1, scope: !33)
!35 = !DILocalVariable(name: "a", scope: !33, file: !1, line: 1, type: !4)
!36 = !DILocalVariable(name: "b", scope: !33, file: !1, line: 1, type: !4)
!37 = !DILocalVariable(name: "g", scope: !33, file: !1, line: 1, type: !4)
!38 = !DILocalVariable(name: "t", scope: !33, file: !1, line: 1, type: !4)
!39 = !DILocalVariable(name: "m", scope: !33, file: !1, line: 1, type: !4)
!40 = !DILocalVariable(name: "w", scope: !33, file: !1, line: 1, type: !10)
!41 = !DILocalVariable(name: "u", scope: !33, file: !1, line: 1, type: !4)
!42 = distinct !DISubprogram(name: "merge", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!43 = !DILocation(line: 1, scope: !42)
!44 = !DILocalVariable(name: "v", scope: !42, file: !1, line: 1, type: !4)
!45 = !DILabel(scope: !42, name: "l", file: !1, line: 1)
!46 = distinct !DISubprogram(name: "rotate", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!47 = !DILocation(line: 1, scope: !46)
!48 = !DILocalVariable(name: "i", scope: !46, file: !1, line: 1, type: !4)
!49 = !DILocalVariable(name: "h", scope: !46, file: !1, line: 1, type: !4)
!50 = !DILocalVariable(name: "s", scope: !46, file: !1, line: 1, type: !4)
!51 = !DILocalVariable(name: "e", scope: !46, file: !1, line: 1, type: !4)
!52 = !DILocalVariable(name: "f", scope: !46, file: !1, line: 1, type: !4)
!53 = distinct !DISubprogram(name: "unroll", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!54 = !DILocation(line: 1, scope: !53)
!55 = !DILocalVariable(name: "i", scope: !53, file: !1, line: 1, type: !4)
!56 = !DILocalVariable(name: "n", scope: !53, file: !1, line: 1, type: !4)
!57 = !DILocalVariable(name: "q", scope: !53, file: !1, line: 1, type: !10)
!58 = distinct !DISubprogram(name: "thread", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!59 = !DILocation(line: 1, scope: !58)
!60 = !DILocalVariable(name: "v", scope: !58, file: !1, line: 1, type: !4)
!61 = !DILocalVariable(name: "w", scope: !58, file: !1, line: 1, type: !4)
!62 = distinct !DISubprogram(name: "widen", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!63 = !DILocation(line: 1, scope: !62)
!64 = !DILocalVariable(name: "i", scope: !62, file: !1, line: 1, type: !4)
!65 = distinct !DISubprogram(name: "callee", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!66 = !DILocation(line: 1, scope: !65)
!67 = !DILocalVariable(name: "x", scope: !65, file: !1, line: 1, type: !4)
!68 = !DILocalVariable(name: "y", scope: !65, file: !1, line: 1, type: !4)
!69 = !DILocalVariable(name: "l", scope: !65, file: !1, line: 1, type: !4)
!70 = distinct !DISubprogram(name: "straight", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!71 = !DILocation(line: 1, scope: !70)
!72 = distinct !DISubprogram(name: "inlined", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!73 = !DILocation(line: 1, scope: !72)
!74 = !DILocalVariable(name: "r", scope: !72, file: !1, line: 1, type: !4)
!75 = !DILocalVariable(name: "o", scope: !72, file: !1, line: 1, type: !4)
!76 = distinct !DISubprogram(name: "no_location", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!77 = !DILocation(line: 1, scope: !76)
!78 = distinct !DISubprogram(name: "tail", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!79 = !DILocation(line: 1, scope: !78)
!80 = !DILocalVariable(name: "n", scope: !78, file: !1, line: 1, type: !4)
!81 = distinct !DISubprogram(name: "pad", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!82 = !DILocation(line: 1, scope: !81)
!83 = !DILocalVariable(name: "v", scope: !81, file: !1, line: 1, type: !4)
!84 = !DILocalVariable(name: "w", scope: !81, file: !1, line: 1, type: !4)
!85 = distinct !DISubprogram(name: "promote", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!86 = !DILocation(line: 1, scope: !85)
!87 = !DILocalVariable(name: "p", scope: !85, file: !1, line: 1, type: !10)
!88 = !DILocalVariable(name: "a", scope: !85, file: !1, line: 1, type: !10)
!89 = distinct !DISubprogram(name: "half", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!90 = !DILocation(line: 1, scope: !89)
!91 = !DILocalVariable(name: "p", scope: !89, file: !1, line: 1, type: !10)
!92 = distinct !DISubprogram(name: "reference", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!93 = !DILocation(line: 1, scope: !92)
!94 = !DILocalVariable(name: "r", scope: !92, file: !1, line: 1, type: !4)
!95 = !DILocalVariable(name: "b", scope: !85, file: !1, line: 1, type: !10)
!96 = distinct !DISubprogram(name: "one_way", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!97 = !DILocation(line: 1, scope: !96)
!98 = !DILocalVariable(name: "w", scope: !96, file: !1, line: 1, type: !4)
!99 = !DILocalVariable(name: "v", scope: !96, file: !1, line: 1, type: !4)
!100 = !DILocalVariable(name: "u", scope: !96, file: !1, line: 1, type: !4)
!101 = distinct !DISubprogram(name: "rounds", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!102 = !DILocation(line: 1, scope: !101)
!103 = !DILocalVariable(name: "v", scope: !101, file: !1, line: 1, type: !4)
!104 = distinct !DISubprogram(name: "dead_loop", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!105 = !DILocation(line: 1, scope: !104)
!106 = !DILocalVariable(name: "x", scope: !104, file: !1, line: 1, type: !4)
!107 = !DILocalVariable(name: "y", scope: !104, file: !1, line: 1, type: !4)
!108 = !DILocalVariable(name: "z", scope: !104, file: !1, line: 1, type: !4)
!109 = distinct !DISubprogram(name: "empty_block", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!110 = !DILocation(line: 1, scope: !109)
!111 = !DILocalVariable(name: "x", scope: !109, file: !1, line: 1, type: !4)
!112 = !DILocalVariable(name: "y", scope: !109, file: !1, line: 1, type: !4)
!114 = distinct !DISubprogram(name: "select", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!115 = !DILocation(line: 1, scope: !114)
!116 = !DILocalVariable(name: "x", scope: !114, file: !1, line: 1, type: !4)
!117 = !DILocalVariable(name: "y", scope: !114, file: !1, line: 1, type: !4)
!119 = distinct !DISubprogram(name: "constant_way", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!120 = !DILocation(line: 1, scope: !119)
!121 = !DILocalVariable(name: "x", scope: !119, file: !1, line: 1, type: !4)
!124 = distinct !DISubprogram(name: "copied_branch", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!125 = !DILocation(line: 1, scope: !124)
!126 = !DILocalVariable(name: "x", scope: !124, file: !1, line: 1, type: !4)
!129 = distinct !DISubprogram(name: "halves", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!130 = !DILocation(line: 1, scope: !129)
!131 = !DILocalVariable(name: "x", scope: !129, file: !1, line: 1, type: !145)
!133 = distinct !DISubprogram(name: "may_change", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!134 = !DILocation(line: 1, scope: !133)
!135 = !DILocalVariable(name: "x", scope: !133, file: !1, line: 1, type: !145)
!137 = distinct !DISubprogram(name: "unknown_length", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!138 = !DILocation(line: 1, scope: !137)
!139 = !DILocalVariable(name: "x", scope: !137, file: !1, line: 1, type: !146)
!141 = distinct !DISubprogram(name: "lost_in_a_loop", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!142 = !DILocation(line: 1, scope: !141)
!143 = !DILocalVariable(name: "x", scope: !141, file: !1, line: 1, type: !4)
!145 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!146 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, elements: !147)
!147 = !{!148}
!148 = !DISubrange(count: -1)
!149 = distinct !DISubprogram(name: "earlier_store", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!150 = !DILocation(line: 1, scope: !149)
!151 = !DILocalVariable(name: "x", scope: !149, file: !1, line: 1, type: !145)
!152 = !DILocalVariable(name: "y", scope: !149, file: !1, line: 1, type: !153)
!153 = !DIBasicType(name: "short", size: 16, encoding: DW_ATE_signed)
!154 = !DILabel(scope: !124, name: "l", file: !1, line: 1)
!158 = distinct !DISubprogram(name: "vectors", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!159 = !DILocation(line: 1, scope: !158)
!160 = !DILocalVariable(name: "x", scope: !158, file: !1, line: 1, type: !145)
!161 = !DILocalVariable(name: "y", scope: !158, file: !1, line: 1, type: !4)
!162 = !DILocalVariable(name: "z", scope: !158, file: !1, line: 1, type: !4)
!155 = !DILabel(scope: !158, name: "l", file: !1, line: 1)
!163 = !DILocation(line: 1, scope: !70)
!164 = !DILocalVariable(name: "x", scope: !70, file: !1, line: 1, type: !4)
!165 = !DILocalVariable(name: "y", scope: !70, file: !1, line: 1, type: !4)
!166 = !DILabel(scope: !70, name: "l", file: !1, line: 1)
!170 = distinct !DISubprogram(name: "store_with_record", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!171 = !DILocation(line: 1, scope: !170)
!172 = !DILocalVariable(name: "x", scope: !170, file: !1, line: 1, type: !145)
!173 = !DILocalVariable(name: "z", scope: !170, file: !1, line: 1, type: !4)
!174 = !DILocalVariable(name: "w", scope: !170, file: !1, line: 1, type: !145)
!175 = distinct !DISubprogram(name: "without_code", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!176 = !DILocation(line: 1, scope: !175)
!177 = !DILocalVariable(name: "x", scope: !175, file: !1, line: 1, type: !4)
!178 = !DILabel(scope: !175, name: "l", file: !1, line: 1)
!179 = distinct !DISubprogram(name: "forward", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!180 = !DILocation(line: 1, scope: !179)
!181 = !DILocalVariable(name: "forwarded", scope: !179, file: !1, line: 1, type: !4)
!182 = distinct !DISubprogram(name: "forward_again", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!183 = !DILocation(line: 1, scope: !182)
!184 = distinct !DISubprogram(name: "calls_without_code", file: !1, line: 1, type: !3, unit: !0, spFlags: DISPFlagDefinition)
!185 = !DILocation(line: 1, scope: !184)
