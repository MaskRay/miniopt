; Every opcode, flag and kind of constant comes back unchanged.
; RUN: llvm-as %s -o %t.1 && opt -discard-value-names %t.1 -o %t.bc && llvm-dis < %t.bc > %t.1.ll
; RUN: miniopt -verify %t.bc -o %t.2.bc 2>&1 | FileCheck %s --allow-empty && llvm-dis < %t.2.bc > %t.2.ll
; RUN: diff %t.1.ll %t.2.ll

; CHECK-NOT: {{.}}

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = external global [4 x i32]
@ti = external constant ptr

declare i32 @__gxx_personality_v0(...)
declare void @use(...)
declare i32 @callee(ptr nonnull, i32)
declare double @llvm.fabs.f64(double)

define i32 @integer(i32 %a, i32 %b) {
  %1 = add nuw i32 %a, %b
  %2 = sub nsw i32 %1, 1
  %3 = mul nuw nsw i32 %2, -1
  %4 = udiv exact i32 %3, %b
  %5 = sdiv i32 %4, %b
  %6 = urem i32 %5, %b
  %7 = srem i32 %6, %b
  %8 = shl nuw i32 %7, 3
  %9 = lshr exact i32 %8, 3
  %10 = ashr i32 %9, 3
  %11 = and i32 %10, 255
  %12 = or disjoint i32 %11, 256
  %13 = xor i32 %12, undef
  %14 = freeze i32 %13
  %15 = icmp samesign ult i32 %14, poison
  %16 = icmp sge i32 %14, %a
  %17 = select i1 %15, i1 %16, i1 false, !prof !9
  %18 = zext nneg i1 %17 to i32
  %19 = sext i32 %18 to i64
  %20 = trunc nuw nsw i64 %19 to i32
  %21 = zext i32 %20 to i128
  %22 = add i128 %21, 36893488147419103232
  %23 = trunc i128 %22 to i32
  ret i32 %23
}

define double @floating(double %x, float %y, x86_fp80 %z, i32 %i) {
  %1 = fadd nnan ninf double %x, 1.500000e+00
  %2 = fsub nsz double %1, %x
  %3 = fmul arcp contract double %2, %x
  %4 = fdiv reassoc afn double %3, %x
  %5 = frem fast double %4, -0.000000e+00
  %6 = fneg nnan double %5
  %7 = fcmp ninf olt double %6, %x
  %8 = select nnan i1 %7, double %6, double %x
  %9 = fptrunc nnan double %8 to float
  %10 = fadd float %9, %y
  %11 = fpext float %10 to double
  %12 = fptosi double %11 to i32
  %13 = fptoui double %11 to i32
  %14 = sitofp i32 %12 to double
  %15 = uitofp nneg i32 %13 to double
  %16 = fadd double %14, %15
  %17 = fadd x86_fp80 %z, 0xK3FFF8000000000000000
  %18 = fptrunc x86_fp80 %17 to double
  %19 = fadd double %16, %18
  %20 = call fast double @llvm.fabs.f64(double %19)
  ret double %20
}

define i32 @atomics(ptr %p, i32 %n) {
  %1 = load atomic i32, ptr %p syncscope("singlethread") acquire, align 8, !tbaa !0, !range !10
  store atomic volatile i32 %1, ptr %p release, align 4
  fence seq_cst
  %2 = atomicrmw volatile add ptr %p, i32 %n monotonic, align 16
  %3 = cmpxchg weak ptr %p, i32 %1, i32 %2 acq_rel acquire, align 4
  %4 = extractvalue { i32, i1 } %3, 0
  ret i32 %4
}

define i64 @memory(ptr %p, i64 %n, i32 %m) {
  %1 = alloca [2 x i32], align 16
  %2 = alloca i8, i64 %n, align 1
  %3 = load volatile i32, ptr %p, align 1, !tbaa !0
  store i32 %3, ptr %1, align 4, !tbaa !0
  store volatile ptr null, ptr %2, align 8, !nontemporal !4
  %4 = load ptr, ptr %p, align 8, !tbaa !5, !nonnull !7, !align !8
  %5 = getelementptr inbounds nuw i8, ptr %4, i64 8
  %6 = getelementptr nusw [4 x i8], ptr %5, i64 %n
  store ptr getelementptr inbounds (i8, ptr @g, i64 -4), ptr %6, align 8
  store i64 ptrtoint (ptr @g to i64), ptr %6, align 8
  %7 = ptrtoint ptr %6 to i64
  %8 = ptrtoaddr ptr %5 to i64
  %9 = add i64 %7, %8
  %10 = inttoptr i64 %9 to ptr
  %11 = addrspacecast ptr %10 to ptr addrspace(1)
  %12 = ptrtoint ptr addrspace(1) %11 to i64
  ret i64 %12
}

define <4 x i32> @vector(<4 x i32> %a, <2 x float> %b, i32 %i) {
  %1 = insertelement <4 x i32> %a, i32 %i, i64 1
  %2 = extractelement <2 x float> %b, i32 %i
  %3 = bitcast float %2 to i32
  %4 = shufflevector <4 x i32> %1, <4 x i32> <i32 1, i32 2, i32 3, i32 4>, <4 x i32> <i32 0, i32 poison, i32 7, i32 2>
  %5 = insertelement <4 x i32> %4, i32 %3, i32 %i
  %6 = add nsw <4 x i32> %5, splat (i32 1)
  ret <4 x i32> %6
}

define i32 @control(i32 %x, ptr %f) personality ptr @__gxx_personality_v0 {
  switch i32 %x, label %1 [
    i32 1, label %5
    i32 -1, label %5
    i32 7, label %3
  ]

1:                                                ; preds = %0
  %2 = icmp eq i32 %x, 9
  br i1 %2, label %3, label %4, !prof !9

3:                                                ; preds = %1, %0
  br label %5

4:                                                ; preds = %1
  unreachable

5:                                                ; preds = %3, %0, %0
  %6 = phi i32 [ 4, %3 ], [ %x, %0 ], [ %x, %0 ]
  %7 = invoke fastcc noundef i32 @callee(ptr nonnull @g, i32 %6) #0
          to label %8 unwind label %10

8:                                                ; preds = %5
  %9 = tail call i32 %f(i32 %7)
  notail call void (...) @use(ptr @control, metadata !7)
  call void asm sideeffect "nop", "~{memory}"()
  ret i32 %9

10:                                               ; preds = %5
  %11 = landingpad { ptr, i32 }
          cleanup
          catch ptr @ti
          filter [1 x ptr] zeroinitializer
  %12 = extractvalue { ptr, i32 } %11, 1
  %13 = insertvalue { ptr, i32 } %11, i32 %12, 1
  resume { ptr, i32 } %13
}

define void @empty() {
  ret void
}

attributes #0 = { nounwind }

!0 = !{!1, !1, i64 0}
!1 = !{!"int", !2, i64 0}
!2 = !{!"omnipotent char", !3, i64 0}
!3 = !{!"root"}
!4 = !{i32 1}
!5 = !{!6, !6, i64 0}
!6 = !{!"any pointer", !2, i64 0}
!7 = !{}
!8 = !{i64 16}
!9 = !{!"branch_weights", i32 536870912, i32 1610612736}
!10 = !{i32 0, i32 9}
