; RUN: miniopt -verify -passes=loop-vectorize -S %s -o - | FileCheck %s
; The writer gives the same vectors.
; RUN: miniopt -passes=loop-vectorize %s -o - | llvm-dis | FileCheck %s

declare double @llvm.fmuladd.f64(double, double, double)
declare double @llvm.fabs.f64(double)

; Two vectors per iteration, whose lanes are joined after the loop. The scalar loop
; runs the rest, or everything if that is little.
; CHECK-LABEL: @sum(
; CHECK:        %[[V3:.*]] = icmp ult i64 %1, 8
; CHECK-NEXT:   br i1 %[[V3]], label %[[V39:.*]], label %[[V14:.*]]
; CHECK:      [[V4:.*]]:
; CHECK-NEXT:   %[[V5:.*]] = phi i64 [ %[[V41:.*]], %[[V39]] ], [ %[[V10:.*]], %[[V4]] ]
; CHECK-NEXT:   %[[V6:.*]] = phi i32 [ %[[V40:.*]], %[[V39]] ], [ %[[V9:.*]], %[[V4]] ]
; CHECK-NEXT:   %[[V7:.*]] = getelementptr inbounds [4 x i8], ptr %0, i64 %[[V5]]
; CHECK-NEXT:   %[[V8:.*]] = load i32, ptr %[[V7]], align 4
; CHECK-NEXT:   %[[V9]] = add nsw i32 %[[V6]], %[[V8]]
; CHECK-NEXT:   %[[V10]] = add nuw i64 %[[V5]], 1
; CHECK-NEXT:   %[[V11:.*]] = icmp eq i64 %[[V10]], %1
; CHECK-NEXT:   br i1 %[[V11]], label %[[V12:.*]], label %[[V4]]
; CHECK:      [[V12]]:
; CHECK-NEXT:   %[[V13:.*]] = phi i32 [ %[[V9]], %[[V4]] ], [ %[[V37:.*]], %[[V31:.*]] ]
; CHECK-NEXT:   ret i32 %[[V13]]
; CHECK:      [[V14]]:
; CHECK-NEXT:   %[[V15:.*]] = and i64 %1, -8
; CHECK-NEXT:   %[[V16:.*]] = insertelement <4 x i32> zeroinitializer, i32 7, i64 0
; CHECK-NEXT:   br label %[[V17:.*]]
; CHECK:      [[V17]]:
; CHECK-NEXT:   %[[V18:.*]] = phi i64 [ 0, %[[V14]] ], [ %[[V22:.*]], %[[V17]] ]
; CHECK-NEXT:   %[[V19:.*]] = phi <4 x i32> [ %[[V16]], %[[V14]] ], [ %[[V27:.*]], %[[V17]] ]
; CHECK-NEXT:   %[[V20:.*]] = phi <4 x i32> [ zeroinitializer, %[[V14]] ], [ %[[V28:.*]], %[[V17]] ]
; CHECK-NEXT:   %[[V21:.*]] = phi i64 [ 0, %[[V14]] ], [ %[[V29:.*]], %[[V17]] ]
; CHECK-NEXT:   %[[V22]] = add i64 %[[V18]], 8
; CHECK-NEXT:   %[[V23:.*]] = getelementptr inbounds [4 x i8], ptr %0, i64 %[[V18]]
; CHECK-NEXT:   %[[V24:.*]] = load <4 x i32>, ptr %[[V23]], align 4
; CHECK-NEXT:   %[[V25:.*]] = getelementptr inbounds [4 x i8], ptr %[[V23]], i64 4
; CHECK-NEXT:   %[[V26:.*]] = load <4 x i32>, ptr %[[V25]], align 4
; CHECK-NEXT:   %[[V27]] = add <4 x i32> %[[V19]], %[[V24]]
; CHECK-NEXT:   %[[V28]] = add <4 x i32> %[[V20]], %[[V26]]
; CHECK-NEXT:   %[[V29]] = add nuw i64 %[[V21]], 8
; CHECK-NEXT:   %[[V30:.*]] = icmp eq i64 %[[V29]], %[[V15]]
; CHECK-NEXT:   br i1 %[[V30]], label %[[V31]], label %[[V17]]
; CHECK:      [[V31]]:
; CHECK-NEXT:   %[[V32:.*]] = add <4 x i32> %[[V27]], %[[V28]]
; CHECK-NEXT:   %[[V33:.*]] = shufflevector <4 x i32> %[[V32]], <4 x i32> poison, <4 x i32> <i32 2, i32 3, i32 poison, i32 poison>
; CHECK-NEXT:   %[[V34:.*]] = add <4 x i32> %[[V32]], %[[V33]]
; CHECK-NEXT:   %[[V35:.*]] = shufflevector <4 x i32> %[[V34]], <4 x i32> poison, <4 x i32> <i32 1, i32 poison, i32 poison, i32 poison>
; CHECK-NEXT:   %[[V36:.*]] = add <4 x i32> %[[V34]], %[[V35]]
; CHECK-NEXT:   %[[V37]] = extractelement <4 x i32> %[[V36]], i64 0
; CHECK-NEXT:   %[[V38:.*]] = icmp eq i64 %[[V15]], %1
; CHECK-NEXT:   br i1 %[[V38]], label %[[V12]], label %[[V39]]
; CHECK:      [[V39]]:
; CHECK-NEXT:   %[[V40]] = phi i32 [ 7, %[[V2:.*]] ], [ %[[V37]], %[[V31]] ]
; CHECK-NEXT:   %[[V41]] = phi i64 [ 0, %[[V2]] ], [ %[[V15]], %[[V31]] ]
; CHECK-NEXT:   br label %[[V4]]
define i32 @sum(ptr %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi i32 [ 7, %2 ], [ %t, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %v = load i32, ptr %p
  %t = add nsw i32 %s, %v
  %j = add nuw i64 %i, 1
  %c = icmp eq i64 %j, %1
  br i1 %c, label %exit, label %loop
exit:
  ret i32 %t
}

; The first lane has the highest address. No iterations are left.
; CHECK-LABEL: @reverse(
; CHECK:        %[[V6:.*]] = phi i64 [ 63, %[[V4:.*]] ], [ %[[V8:.*]], %[[V5:.*]] ]
; CHECK-NEXT:   %[[V7:.*]] = phi i64 [ 0, %[[V4]] ], [ %[[V23:.*]], %[[V5]] ]
; CHECK-NEXT:   %[[V8]] = add i64 %[[V6]], -16
; CHECK-NEXT:   %[[V9:.*]] = getelementptr inbounds [2 x i8], ptr %0, i64 %[[V6]]
; CHECK-NEXT:   %[[V10:.*]] = getelementptr inbounds [2 x i8], ptr %[[V9]], i64 -7
; CHECK-NEXT:   %[[V11:.*]] = load <8 x i16>, ptr %[[V10]], align 2
; CHECK-NEXT:   %[[V12:.*]] = shufflevector <8 x i16> %[[V11]], <8 x i16> poison, <8 x i32> <i32 7, i32 6, i32 5, i32 4, i32 3, i32 2, i32 1, i32 0>
; CHECK-NEXT:   %[[V13:.*]] = getelementptr inbounds [2 x i8], ptr %[[V9]], i64 -15
; CHECK-NEXT:   %[[V14:.*]] = load <8 x i16>, ptr %[[V13]], align 2
; CHECK-NEXT:   %[[V15:.*]] = shufflevector <8 x i16> %[[V14]], <8 x i16> poison, <8 x i32> <i32 7, i32 6, i32 5, i32 4, i32 3, i32 2, i32 1, i32 0>
; CHECK-NEXT:   %[[V16:.*]] = add <8 x i16> %[[V12]], splat (i16 5)
; CHECK-NEXT:   %[[V17:.*]] = add <8 x i16> %[[V15]], splat (i16 5)
; CHECK-NEXT:   %[[V18:.*]] = getelementptr inbounds [2 x i8], ptr %1, i64 %[[V6]]
; CHECK-NEXT:   %[[V19:.*]] = getelementptr inbounds [2 x i8], ptr %[[V18]], i64 -7
; CHECK-NEXT:   %[[V20:.*]] = shufflevector <8 x i16> %[[V16]], <8 x i16> poison, <8 x i32> <i32 7, i32 6, i32 5, i32 4, i32 3, i32 2, i32 1, i32 0>
; CHECK-NEXT:   store <8 x i16> %[[V20]], ptr %[[V19]], align 2
; CHECK-NEXT:   %[[V21:.*]] = getelementptr inbounds [2 x i8], ptr %[[V18]], i64 -15
; CHECK-NEXT:   %[[V22:.*]] = shufflevector <8 x i16> %[[V17]], <8 x i16> poison, <8 x i32> <i32 7, i32 6, i32 5, i32 4, i32 3, i32 2, i32 1, i32 0>
; CHECK-NEXT:   store <8 x i16> %[[V22]], ptr %[[V21]], align 2
; CHECK-NEXT:   %[[V23]] = add nuw i64 %[[V7]], 16
; CHECK-NEXT:   %[[V24:.*]] = icmp eq i64 %[[V23]], 64
; CHECK-NEXT:   br i1 %[[V24]], label %[[V25:.*]], label %[[V5]]
; CHECK-NOT:    phi
define void @reverse(ptr noalias %0, ptr noalias %1) {
  br label %loop
loop:
  %i = phi i64 [ 63, %2 ], [ %j, %loop ]
  %p = getelementptr inbounds i16, ptr %0, i64 %i
  %v = load i16, ptr %p
  %w = add i16 %v, 5
  %q = getelementptr inbounds i16, ptr %1, i64 %i
  store i16 %w, ptr %q
  %j = add nsw i64 %i, -1
  %c = icmp sgt i64 %i, 0
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; The scalar loop runs if the second array starts 1 to 31 bytes after the first.
; Then a store changes what a later lane has loaded already.
; CHECK-LABEL: @overlap(
; CHECK:        %[[V4:.*]] = icmp ult i64 1, %2
; CHECK-NEXT:   %[[V5:.*]] = select i1 %[[V4]], i64 %2, i64 1
; CHECK-NEXT:   %[[V6:.*]] = icmp ult i64 %[[V5]], 6
; CHECK-NEXT:   br i1 %[[V6]], label %[[V36:.*]], label %[[V38:.*]]
; CHECK:        %[[V19:.*]] = phi i64 [ 0, %[[V16:.*]] ], [ %[[V21:.*]], %[[V18:.*]] ]
; CHECK-NEXT:   %[[V20:.*]] = phi i64 [ 0, %[[V16]] ], [ %[[V32:.*]], %[[V18]] ]
; CHECK-NEXT:   %[[V21]] = add i64 %[[V19]], 4
; CHECK-NEXT:   %[[V22:.*]] = getelementptr inbounds [8 x i8], ptr %0, i64 %[[V19]]
; CHECK-NEXT:   %[[V23:.*]] = load <2 x double>, ptr %[[V22]], align 8
; CHECK-NEXT:   %[[V24:.*]] = getelementptr inbounds [8 x i8], ptr %[[V22]], i64 2
; CHECK-NEXT:   %[[V25:.*]] = load <2 x double>, ptr %[[V24]], align 8
; CHECK-NEXT:   %[[V26:.*]] = fmul contract <2 x double> %[[V23]], splat (double 3.000000e+00)
; CHECK-NEXT:   %[[V27:.*]] = fadd contract <2 x double> %[[V26]], splat (double 1.000000e+00)
; CHECK-NEXT:   %[[V28:.*]] = fmul contract <2 x double> %[[V25]], splat (double 3.000000e+00)
; CHECK-NEXT:   %[[V29:.*]] = fadd contract <2 x double> %[[V28]], splat (double 1.000000e+00)
; CHECK-NEXT:   %[[V30:.*]] = getelementptr inbounds [8 x i8], ptr %1, i64 %[[V19]]
; CHECK-NEXT:   store <2 x double> %[[V27]], ptr %[[V30]], align 8
; CHECK-NEXT:   %[[V31:.*]] = getelementptr inbounds [8 x i8], ptr %[[V30]], i64 2
; CHECK-NEXT:   store <2 x double> %[[V29]], ptr %[[V31]], align 8
; CHECK-NEXT:   %[[V32]] = add nuw i64 %[[V20]], 4
; CHECK-NEXT:   %[[V33:.*]] = icmp eq i64 %[[V32]], %[[V17:.*]]
; CHECK-NEXT:   br i1 %[[V33]], label %[[V34:.*]], label %[[V18]]
; CHECK:      [[V36]]:
; CHECK-NEXT:   %[[V37:.*]] = phi i64 [ 0, %[[V3:.*]] ], [ 0, %[[V38]] ], [ %[[V17]], %[[V34]] ]
; CHECK-NEXT:   br label %[[V7:.*]]
; CHECK:      [[V38]]:
; CHECK-NEXT:   %[[V39:.*]] = ptrtoint ptr %1 to i64
; CHECK-NEXT:   %[[V40:.*]] = ptrtoint ptr %0 to i64
; CHECK-NEXT:   %[[V41:.*]] = sub i64 %[[V39]], %[[V40]]
; CHECK-NEXT:   %[[V42:.*]] = sub i64 %[[V41]], 1
; CHECK-NEXT:   %[[V43:.*]] = icmp ult i64 %[[V42]], 31
; CHECK-NEXT:   br i1 %[[V43]], label %[[V36]], label %[[V16]]
define void @overlap(ptr %0, ptr %1, i64 %2) {
  br label %loop
loop:
  %i = phi i64 [ 0, %3 ], [ %j, %loop ]
  %p = getelementptr inbounds double, ptr %0, i64 %i
  %v = load double, ptr %p
  %w = call double @llvm.fmuladd.f64(double %v, double 3.0, double 1.0)
  %q = getelementptr inbounds double, ptr %1, i64 %i
  store double %w, ptr %q
  %j = add nsw i64 %i, 1
  %c = icmp ult i64 %j, %2
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; Two lanes, and both arrays are written. The second one may not start from 3 bytes
; before the first, for the load from %q2, to 19 after it, for that from %q1.
; CHECK-LABEL: @overlap_both(
; CHECK:        %[[A:.*]] = ptrtoint ptr %1 to i64
; CHECK-NEXT:   %[[B:.*]] = ptrtoint ptr %0 to i64
; CHECK-NEXT:   %[[C:.*]] = sub i64 %[[A]], %[[B]]
; CHECK-NEXT:   %[[D:.*]] = sub i64 %[[C]], -3
; CHECK-NEXT:   icmp ult i64 %[[D]], 23
define void @overlap_both(ptr %0, ptr %1, i64 %2) {
  br label %loop
loop:
  %i = phi i64 [ 0, %3 ], [ %j, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %p1 = getelementptr inbounds i8, ptr %p, i64 4
  %v = load i32, ptr %p1
  %q = getelementptr inbounds i32, ptr %1, i64 %i
  store i32 %v, ptr %q
  %q2 = getelementptr inbounds i8, ptr %q, i64 8
  %w2 = load i32, ptr %q2
  %q1 = getelementptr inbounds i8, ptr %q, i64 -8
  %w1 = load i32, ptr %q1
  %w = add i32 %w1, %w2
  %p3 = getelementptr inbounds i8, ptr %p, i64 12
  store i32 %w, ptr %p3
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, %2
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; Steps differ, so the ranges are compared. That of the first array ends behind
; the second load of the last iteration.
; CHECK-LABEL: @overlap_group(
; CHECK:        %[[V44:.*]] = mul i64 %{{.*}}, 8
; CHECK-NEXT:   %[[V45:.*]] = getelementptr i8, ptr %0, i64 %[[V44]]
; CHECK-NEXT:   %[[V46:.*]] = getelementptr i8, ptr %[[V45]], i64 16
; CHECK:        icmp ult ptr %1, %[[V46]]
define void @overlap_group(ptr %0, ptr %1, i64 %2) {
  br label %4
4:
  %5 = phi i64 [ 0, %3 ], [ %12, %4 ]
  %6 = getelementptr inbounds [8 x i8], ptr %0, i64 %5
  %7 = load i64, ptr %6, align 8
  %8 = getelementptr inbounds i8, ptr %6, i64 8
  %9 = load i64, ptr %8, align 8
  %10 = add i64 %7, %9
  %11 = getelementptr inbounds [16 x i8], ptr %1, i64 %5
  store i64 %10, ptr %11, align 8
  %12 = add nuw i64 %5, 1
  %13 = icmp ult i64 %12, %2
  br i1 %13, label %4, label %14
14:
  ret void
}

; A value is loaded four iterations after it is stored. One iteration is left.
; CHECK-LABEL: @distance4(
; CHECK:        %[[V13:.*]] = phi i64 [ 0, %[[V11:.*]] ], [ %[[V15:.*]], %[[V12:.*]] ]
; CHECK-NEXT:   %[[V14:.*]] = phi i64 [ 0, %[[V11]] ], [ %[[V20:.*]], %[[V12]] ]
; CHECK-NEXT:   %[[V15]] = add i64 %[[V13]], 4
; CHECK-NEXT:   %[[V16:.*]] = getelementptr inbounds [4 x i8], ptr %0, i64 %[[V13]]
; CHECK-NEXT:   %[[V17:.*]] = load <4 x float>, ptr %[[V16]], align 4
; CHECK-NEXT:   %[[V18:.*]] = fmul <4 x float> %[[V17]], splat (float 2.000000e+00)
; CHECK-NEXT:   %[[V19:.*]] = getelementptr inbounds i8, ptr %[[V16]], i64 16
; CHECK-NEXT:   store <4 x float> %[[V18]], ptr %[[V19]], align 4
; CHECK-NEXT:   %[[V20]] = add nuw i64 %[[V14]], 4
; CHECK-NEXT:   %[[V21:.*]] = icmp eq i64 %[[V20]], 100
; CHECK-NEXT:   br i1 %[[V21]], label %[[V22:.*]], label %[[V12]]
; CHECK:        %[[V24:.*]] = phi i64 [ 100, %[[V22]] ]
; CHECK-NEXT:   br label %[[V2:.*]]
define void @distance4(ptr %0) {
  br label %loop
loop:
  %i = phi i64 [ 0, %1 ], [ %j, %loop ]
  %p = getelementptr inbounds float, ptr %0, i64 %i
  %v = load float, ptr %p
  %w = fmul float %v, 2.0
  %q = getelementptr inbounds i8, ptr %p, i64 16
  store float %w, ptr %q
  %j = add nsw i64 %i, 1
  %c = icmp slt i64 %j, 101
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; The vector loop runs once, so its exit condition is true.
; CHECK-LABEL: @once(
; CHECK:         fmul <4 x float>
; CHECK:         br i1 true, label
define void @once(ptr %0) {
  br label %loop
loop:
  %i = phi i64 [ 0, %1 ], [ %j, %loop ]
  %p = getelementptr inbounds float, ptr %0, i64 %i
  %v = load float, ptr %p
  %w = fmul float %v, 2.0
  store float %w, ptr %p
  %j = add nsw i64 %i, 1
  %c = icmp slt i64 %j, 4
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; Vectors would load parts of two recent stores.
; CHECK-LABEL: @distance3(
; CHECK-NOT:     <{{[0-9]+}} x
define void @distance3(ptr %0) {
  br label %loop
loop:
  %i = phi i64 [ 0, %1 ], [ %j, %loop ]
  %p = getelementptr inbounds float, ptr %0, i64 %i
  %v = load float, ptr %p
  %w = fmul float %v, 2.0
  %q = getelementptr inbounds i8, ptr %p, i64 12
  store float %w, ptr %q
  %j = add nsw i64 %i, 1
  %c = icmp slt i64 %j, 101
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; CHECK-LABEL: @backward(
; CHECK:         load <2 x float>
define void @backward(ptr %0) {
  br label %loop
loop:
  %i = phi i64 [ 101, %1 ], [ %j, %loop ]
  %p = getelementptr inbounds float, ptr %0, i64 %i
  %v = load float, ptr %p
  %w = fmul float %v, 2.0
  %q = getelementptr inbounds i8, ptr %p, i64 -8
  store float %w, ptr %q
  %j = add nsw i64 %i, -1
  %c = icmp sgt i64 %j, 0
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; A store overwrites half of the one before.
; CHECK-LABEL: @overwritten(
; CHECK-NOT:     <{{[0-9]+}} x
define void @overwritten(ptr %0, i32 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %p = getelementptr inbounds i16, ptr %0, i64 %i
  store i32 %1, ptr %p
  %j = add nuw i64 %i, 1
  %e = icmp eq i64 %j, 400
  br i1 %e, label %exit, label %loop
exit:
  ret void
}

; Elements that are not consecutive are loaded one by one. All lanes of a minimum
; start from the same value.
; CHECK-LABEL: @stride(
; CHECK:        %[[V7:.*]] = phi i64 [ 0, %[[V5:.*]] ], [ %[[V11:.*]], %[[V6:.*]] ]
; CHECK-NEXT:   %[[V8:.*]] = phi <4 x i32> [ splat (i32 5), %[[V5]] ], [ %[[V45:.*]], %[[V6]] ]
; CHECK-NEXT:   %[[V9:.*]] = phi <4 x i32> [ splat (i32 5), %[[V5]] ], [ %[[V46:.*]], %[[V6]] ]
; CHECK-NEXT:   %[[V10:.*]] = phi i64 [ 0, %[[V5]] ], [ %[[V47:.*]], %[[V6]] ]
; CHECK-NEXT:   %[[V11]] = add i64 %[[V7]], 8
; CHECK-NEXT:   %[[V12:.*]] = mul nuw nsw i64 %[[V7]], 12
; CHECK-NEXT:   %[[V13:.*]] = getelementptr inbounds i8, ptr %0, i64 %[[V12]]
; CHECK-NEXT:   %[[V14:.*]] = load i32, ptr %[[V13]], align 4
; CHECK-NEXT:   %[[V15:.*]] = insertelement <4 x i32> poison, i32 %[[V14]], i64 0
; CHECK-NEXT:   %[[V16:.*]] = getelementptr i8, ptr %[[V13]], i64 12
; CHECK-NEXT:   %[[V17:.*]] = load i32, ptr %[[V16]], align 4
; CHECK-NEXT:   %[[V18:.*]] = insertelement <4 x i32> %[[V15]], i32 %[[V17]], i64 1
; CHECK-NEXT:   %[[V19:.*]] = getelementptr i8, ptr %[[V13]], i64 24
; CHECK-NEXT:   %[[V20:.*]] = load i32, ptr %[[V19]], align 4
; CHECK-NEXT:   %[[V21:.*]] = insertelement <4 x i32> %[[V18]], i32 %[[V20]], i64 2
; CHECK-NEXT:   %[[V22:.*]] = getelementptr i8, ptr %[[V13]], i64 36
; CHECK-NEXT:   %[[V23:.*]] = load i32, ptr %[[V22]], align 4
; CHECK-NEXT:   %[[V24:.*]] = insertelement <4 x i32> %[[V21]], i32 %[[V23]], i64 3
; CHECK-NEXT:   %[[V25:.*]] = getelementptr i8, ptr %[[V13]], i64 48
; CHECK-NEXT:   %[[V26:.*]] = load i32, ptr %[[V25]], align 4
; CHECK-NEXT:   %[[V27:.*]] = insertelement <4 x i32> poison, i32 %[[V26]], i64 0
; CHECK-NEXT:   %[[V28:.*]] = getelementptr i8, ptr %[[V13]], i64 60
; CHECK-NEXT:   %[[V29:.*]] = load i32, ptr %[[V28]], align 4
; CHECK-NEXT:   %[[V30:.*]] = insertelement <4 x i32> %[[V27]], i32 %[[V29]], i64 1
; CHECK-NEXT:   %[[V31:.*]] = getelementptr i8, ptr %[[V13]], i64 72
; CHECK-NEXT:   %[[V32:.*]] = load i32, ptr %[[V31]], align 4
; CHECK-NEXT:   %[[V33:.*]] = insertelement <4 x i32> %[[V30]], i32 %[[V32]], i64 2
; CHECK-NEXT:   %[[V34:.*]] = getelementptr i8, ptr %[[V13]], i64 84
; CHECK-NEXT:   %[[V35:.*]] = load i32, ptr %[[V34]], align 4
; CHECK-NEXT:   %[[V36:.*]] = insertelement <4 x i32> %[[V33]], i32 %[[V35]], i64 3
; CHECK-NEXT:   %[[V37:.*]] = getelementptr inbounds [4 x i8], ptr %1, i64 %[[V7]]
; CHECK-NEXT:   %[[V38:.*]] = load <4 x i32>, ptr %[[V37]], align 4
; CHECK-NEXT:   %[[V39:.*]] = getelementptr inbounds [4 x i8], ptr %[[V37]], i64 4
; CHECK-NEXT:   %[[V40:.*]] = load <4 x i32>, ptr %[[V39]], align 4
; CHECK-NEXT:   %[[V41:.*]] = add <4 x i32> %[[V24]], %[[V38]]
; CHECK-NEXT:   %[[V42:.*]] = add <4 x i32> %[[V36]], %[[V40]]
; CHECK-NEXT:   %[[V43:.*]] = icmp slt <4 x i32> %[[V41]], %[[V8]]
; CHECK-NEXT:   %[[V44:.*]] = icmp slt <4 x i32> %[[V42]], %[[V9]]
; CHECK-NEXT:   %[[V45]] = select <4 x i1> %[[V43]], <4 x i32> %[[V41]], <4 x i32> %[[V8]]
; CHECK-NEXT:   %[[V46]] = select <4 x i1> %[[V44]], <4 x i32> %[[V42]], <4 x i32> %[[V9]]
; CHECK-NEXT:   %[[V47]] = add nuw i64 %[[V10]], 8
; CHECK-NEXT:   %[[V48:.*]] = icmp eq i64 %[[V47]], 400
; CHECK-NEXT:   br i1 %[[V48]], label %[[V49:.*]], label %[[V6]]
; CHECK:      [[V49]]:
; CHECK-NEXT:   %[[V50:.*]] = icmp sle <4 x i32> %[[V45]], %[[V46]]
; CHECK-NEXT:   %[[V51:.*]] = select <4 x i1> %[[V50]], <4 x i32> %[[V45]], <4 x i32> %[[V46]]
; CHECK-NEXT:   %[[V52:.*]] = shufflevector <4 x i32> %[[V51]], <4 x i32> poison, <4 x i32> <i32 2, i32 3, i32 poison, i32 poison>
; CHECK-NEXT:   %[[V53:.*]] = icmp sle <4 x i32> %[[V51]], %[[V52]]
; CHECK-NEXT:   %[[V54:.*]] = select <4 x i1> %[[V53]], <4 x i32> %[[V51]], <4 x i32> %[[V52]]
; CHECK-NEXT:   %[[V55:.*]] = shufflevector <4 x i32> %[[V54]], <4 x i32> poison, <4 x i32> <i32 1, i32 poison, i32 poison, i32 poison>
; CHECK-NEXT:   %[[V56:.*]] = icmp sle <4 x i32> %[[V54]], %[[V55]]
; CHECK-NEXT:   %[[V57:.*]] = select <4 x i1> %[[V56]], <4 x i32> %[[V54]], <4 x i32> %[[V55]]
; CHECK-NEXT:   %[[V58:.*]] = extractelement <4 x i32> %[[V57]], i64 0
; CHECK-NEXT:   br label %[[V3:.*]]
define i32 @stride(ptr noalias %0, ptr noalias %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %m = phi i32 [ 5, %2 ], [ %n, %loop ]
  %d = mul nuw nsw i64 %i, 12
  %p = getelementptr inbounds i8, ptr %0, i64 %d
  %v = load i32, ptr %p
  %q = getelementptr inbounds i32, ptr %1, i64 %i
  %w = load i32, ptr %q
  %x = add i32 %v, %w
  %c = icmp slt i32 %x, %m
  %n = select i1 %c, i32 %x, i32 %m
  %j = add nuw i64 %i, 1
  %e = icmp eq i64 %j, 400
  br i1 %e, label %exit, label %loop
exit:
  ret i32 %n
}

; Each lane skips other iterations.
; CHECK-LABEL: @skipped(
; CHECK:        %[[V11:.*]] = phi <4 x i32> [ %[[V6:.*]], %[[V5:.*]] ], [ %[[V23:.*]], %[[V9:.*]] ]
; CHECK-NEXT:   %[[V12:.*]] = phi <4 x i32> [ zeroinitializer, %[[V5]] ], [ %[[V24:.*]], %[[V9]] ]
; CHECK:        %[[V19:.*]] = icmp sgt <4 x i32> %[[V16:.*]], %[[V8:.*]]
; CHECK-NEXT:   %[[V20:.*]] = icmp sgt <4 x i32> %[[V18:.*]], %[[V8]]
; CHECK-NEXT:   %[[V21:.*]] = add <4 x i32> %[[V11]], %[[V16]]
; CHECK-NEXT:   %[[V22:.*]] = add <4 x i32> %[[V12]], %[[V18]]
; CHECK-NEXT:   %[[V23]] = select <4 x i1> %[[V19]], <4 x i32> %[[V21]], <4 x i32> %[[V11]]
; CHECK-NEXT:   %[[V24]] = select <4 x i1> %[[V20]], <4 x i32> %[[V22]], <4 x i32> %[[V12]]
; CHECK:        %[[V28:.*]] = add <4 x i32> %[[V23]], %[[V24]]
; CHECK:        %[[V30:.*]] = add <4 x i32> %[[V28]], %[[V29:.*]]
; CHECK:        %[[V32:.*]] = add <4 x i32> %[[V30]], %[[V31:.*]]
define i32 @skipped(ptr %0, i32 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi i32 [ 0, %2 ], [ %u, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %v = load i32, ptr %p
  %c = icmp sgt i32 %v, %1
  %t = add nsw i32 %s, %v
  %u = select i1 %c, i32 %t, i32 %s
  %j = add nuw i64 %i, 1
  %e = icmp eq i64 %j, 400
  br i1 %e, label %exit, label %loop
exit:
  ret i32 %u
}

; CHECK-LABEL: @restart(
; CHECK-NOT:     <{{[0-9]+}} x
define i32 @restart(ptr %0, i32 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi i32 [ 0, %2 ], [ %u, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %v = load i32, ptr %p
  %c = icmp sgt i32 %v, %1
  %t = add nsw i32 %s, %v
  %u = select i1 %c, i32 %t, i32 %v
  %j = add nuw i64 %i, 1
  %e = icmp eq i64 %j, 400
  br i1 %e, label %exit, label %loop
exit:
  ret i32 %u
}

; The number of iterations fits the narrow type of the bound.
; CHECK-LABEL: @narrow(
; CHECK:        %[[V3:.*]] = icmp slt i32 1, %1
; CHECK-NEXT:   %[[V4:.*]] = select i1 %[[V3]], i32 %1, i32 1
; CHECK-NEXT:   %[[V5:.*]] = sub i32 %[[V4]], 1
; CHECK-NEXT:   %[[V6:.*]] = zext i32 %[[V5]] to i64
; CHECK-NEXT:   %[[V7:.*]] = add i64 %[[V6]], 1
; CHECK-NEXT:   %[[V8:.*]] = icmp ult i64 %[[V7]], 8
; CHECK-NEXT:   br i1 %[[V8]], label %[[V37:.*]], label %[[V17:.*]]
; CHECK:      [[V17]]:
; CHECK-NEXT:   %[[V18:.*]] = and i64 %[[V7]], -8
; CHECK-NEXT:   %[[V19:.*]] = insertelement <4 x i32> poison, i32 0, i64 0
; CHECK-NEXT:   %[[V20:.*]] = insertelement <4 x i32> %[[V19]], i32 1, i64 1
; CHECK-NEXT:   %[[V21:.*]] = insertelement <4 x i32> %[[V20]], i32 2, i64 2
; CHECK-NEXT:   %[[V22:.*]] = insertelement <4 x i32> %[[V21]], i32 3, i64 3
; CHECK-NEXT:   %[[V23:.*]] = add <4 x i32> zeroinitializer, %[[V22]]
; CHECK-NEXT:   br label %[[V24:.*]]
; CHECK:      [[V24]]:
; CHECK-NEXT:   %[[V25:.*]] = phi <4 x i32> [ %[[V23]], %[[V17]] ], [ %[[V31:.*]], %[[V24]] ]
; CHECK-NEXT:   %[[V26:.*]] = phi i64 [ 0, %[[V17]] ], [ %[[V28:.*]], %[[V24]] ]
; CHECK-NEXT:   %[[V27:.*]] = phi i64 [ 0, %[[V17]] ], [ %[[V33:.*]], %[[V24]] ]
; CHECK-NEXT:   %[[V28]] = add i64 %[[V26]], 8
; CHECK-NEXT:   %[[V29:.*]] = getelementptr inbounds [4 x i8], ptr %0, i64 %[[V26]]
; CHECK-NEXT:   %[[V30:.*]] = add <4 x i32> %[[V25]], splat (i32 4)
; CHECK-NEXT:   %[[V31]] = add <4 x i32> %[[V25]], splat (i32 8)
; CHECK-NEXT:   store <4 x i32> %[[V25]], ptr %[[V29]], align 4
; CHECK-NEXT:   %[[V32:.*]] = getelementptr inbounds [4 x i8], ptr %[[V29]], i64 4
; CHECK-NEXT:   store <4 x i32> %[[V30]], ptr %[[V32]], align 4
; CHECK-NEXT:   %[[V33]] = add nuw i64 %[[V27]], 8
; CHECK-NEXT:   %[[V34:.*]] = icmp eq i64 %[[V33]], %[[V18]]
; CHECK-NEXT:   br i1 %[[V34]], label %[[V35:.*]], label %[[V24]]
define void @narrow(ptr %0, i32 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %v = trunc nsw i64 %i to i32
  store i32 %v, ptr %p
  %j = add nuw nsw i64 %i, 1
  %n = trunc nsw i64 %j to i32
  %c = icmp slt i32 %n, %1
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; Values after the loop are those of the last lane.
; CHECK-LABEL: @last(
; CHECK:        %[[V13:.*]] = icmp ne i64 %[[V12:.*]], %3
; CHECK-NEXT:   br i1 %[[V13]], label %[[V6:.*]], label %[[V14:.*]]
; CHECK:      [[V14]]:
; CHECK-NEXT:   %[[V15:.*]] = phi i64 [ %[[V7:.*]], %[[V6]] ], [ %[[V39:.*]], %[[V38:.*]] ]
; CHECK-NEXT:   %[[V16:.*]] = phi i32 [ %[[V11:.*]], %[[V6]] ], [ %[[V40:.*]], %[[V38]] ]
; CHECK-NEXT:   %[[V17:.*]] = trunc i64 %[[V15]] to i32
; CHECK-NEXT:   %[[V18:.*]] = add i32 %[[V16]], %[[V17]]
; CHECK-NEXT:   ret i32 %[[V18]]
; CHECK:      [[V19:.*]]:
; CHECK-NEXT:   %[[V20:.*]] = and i64 %3, -8
; CHECK-NEXT:   %[[V21:.*]] = insertelement <4 x i32> poison, i32 %1, i64 0
; CHECK-NEXT:   %[[V22:.*]] = shufflevector <4 x i32> %[[V21]], <4 x i32> poison, <4 x i32> zeroinitializer
; CHECK:        %[[V24:.*]] = phi i64 [ 0, %[[V19]] ], [ %[[V26:.*]], %[[V23:.*]] ]
; CHECK-NEXT:   %[[V25:.*]] = phi i64 [ 0, %[[V19]] ], [ %[[V36:.*]], %[[V23]] ]
; CHECK-NEXT:   %[[V26]] = add i64 %[[V24]], 8
; CHECK:        %[[V31:.*]] = xor <4 x i32> %[[V28:.*]], %[[V22]]
; CHECK-NEXT:   %[[V32:.*]] = xor <4 x i32> %[[V30:.*]], %[[V22]]
; CHECK-NEXT:   %[[V33:.*]] = select i1 %2, <4 x i32> %[[V31]], <4 x i32> splat (i32 9)
; CHECK-NEXT:   %[[V34:.*]] = select i1 %2, <4 x i32> %[[V32]], <4 x i32> splat (i32 9)
; CHECK:        %[[V36]] = add nuw i64 %[[V25]], 8
; CHECK:      [[V38]]:
; CHECK-NEXT:   %[[V39]] = add i64 %[[V20]], -1
; CHECK-NEXT:   %[[V40]] = extractelement <4 x i32> %[[V34]], i64 3
; CHECK-NEXT:   %[[V41:.*]] = icmp eq i64 %[[V20]], %3
define i32 @last(ptr %0, i32 %1, i1 %2, i64 %3) {
  br label %loop
loop:
  %i = phi i64 [ 0, %4 ], [ %j, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %v = load i32, ptr %p
  %x = xor i32 %v, %1
  %w = select i1 %2, i32 %x, i32 9
  store i32 %w, ptr %p
  %j = add nuw i64 %i, 1
  %c = icmp ne i64 %j, %3
  br i1 %c, label %loop, label %exit
exit:
  %r = phi i32 [ %w, %loop ]
  %k = trunc i64 %i to i32
  %y = add i32 %r, %k
  ret i32 %y
}

; Of two zeros with different signs, the first one stays. The scalar loop finds it.
; CHECK-LABEL: @greatest(
; CHECK:        %[[C:.*]] = fcmp ogt <4 x float> %[[V:.*]], %[[M:.*]]
; CHECK:        select <4 x i1> %[[C]], <4 x float> %[[V]], <4 x float> %[[M]]
; CHECK:        fcmp ogt <4 x float>
; CHECK:        fcmp ogt <4 x float>
; CHECK:        fcmp ogt <4 x float>
; CHECK:        %[[E:.*]] = extractelement <4 x float> %{{.*}}, i64 0
; CHECK-NEXT:   %[[Z:.*]] = fcmp oeq float %[[E]], 0.000000e+00
; CHECK-NEXT:   %[[F:.*]] = freeze i1 %[[Z]]
; CHECK-NEXT:   br i1 %[[F]], label %[[REST:.*]], label %[[NEXT:.*]]
; CHECK:      [[REST]]:
; CHECK-NEXT:   phi float [ %1, %{{.*}} ], [ %1, %{{.*}} ], [ %[[E]], %[[NEXT]] ]
; CHECK-NEXT:   phi i64 [ 0, %{{.*}} ], [ 0, %{{.*}} ], [ %{{.*}}, %[[NEXT]] ]
; CHECK:      [[NEXT]]:
; CHECK-NEXT:   icmp eq i64
define float @greatest(ptr %0, float %1, i64 %2) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %m = phi float [ %1, %entry ], [ %n, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load float, ptr %p
  %c = fcmp ogt float %x, %m
  %n = select i1 %c, float %x, float %m
  %j = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %j, %2
  br i1 %done, label %exit, label %loop
exit:
  ret float %n
}

; No absolute value is -0. NaNs are not taken.
; CHECK-LABEL: @least_abs(
; CHECK:        %[[I:.*]] = bitcast <2 x double> %{{.*}} to <2 x i64>
; CHECK-NEXT:   %[[A:.*]] = and <2 x i64> %[[I]], splat (i64 9223372036854775807)
; CHECK-NEXT:   bitcast <2 x i64> %[[A]] to <2 x double>
; CHECK:        fcmp uge <2 x double>
; CHECK:        fcmp olt <2 x double>
; CHECK:        fcmp olt <2 x double>
; CHECK-NEXT:   select
; CHECK-NEXT:   %[[E:.*]] = extractelement
; CHECK-NEXT:   br label
define double @least_abs(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %m = phi double [ 1.0e30, %entry ], [ %n, %loop ]
  %p = getelementptr inbounds [8 x i8], ptr %0, i64 %i
  %x = load double, ptr %p
  %y = call double @llvm.fabs.f64(double %x)
  %c = fcmp uge double %y, %m
  %n = select i1 %c, double %m, double %y
  %j = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  ret double %n
}

; A maximum is not 0 if it starts from 1, but a minimum may be.
; CHECK-LABEL: @from_one(
; CHECK:        fcmp oeq float
; CHECK-NOT:    fcmp oeq
define float @from_one(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %m = phi float [ 1.0, %entry ], [ %n, %loop ]
  %k = phi float [ 1.0, %entry ], [ %l, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load float, ptr %p
  %c = fcmp olt float %m, %x
  %n = select i1 %c, float %x, float %m
  %d = fcmp ogt float %k, %x
  %l = select i1 %d, float %x, float %k
  %j = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  %s = fadd float %n, %l
  ret float %s
}

; The scalar loop cannot run again after the stores.
; CHECK-LABEL: @greatest_stored(
; CHECK-NOT:    <4 x float>
define float @greatest_stored(ptr noalias %0, ptr noalias %1) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %m = phi float [ -1.0, %entry ], [ %n, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load float, ptr %p
  %c = fcmp ogt float %x, %m
  %n = select i1 %c, float %x, float %m
  %q = getelementptr inbounds [4 x i8], ptr %1, i64 %i
  store float %x, ptr %q
  %j = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  ret float %n
}

; This takes a NaN, and the number after it.
; CHECK-LABEL: @takes_nan(
; CHECK-NOT:    <4 x float>
define float @takes_nan(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %m = phi float [ 0.0, %entry ], [ %n, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load float, ptr %p
  %c = fcmp oge float %m, %x
  %n = select i1 %c, float %m, float %x
  %j = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  ret float %n
}

; The last match is the greatest %i, or -1, which is less than each. A match hides
; a poison condition before it.
; CHECK-LABEL: @last_match(
; CHECK:        phi <4 x i32> [ splat (i32 -1), %{{.*}} ]
; CHECK:        %[[F:.*]] = freeze <4 x i1>
; CHECK-NEXT:   select <4 x i1> %[[F]]
; CHECK:        icmp sgt <4 x i32>
; CHECK:        icmp sgt <4 x i32>
define i32 @last_match(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %k = phi i32 [ -1, %entry ], [ %l, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load i32, ptr %p
  %c = icmp slt i32 %x, 0
  %t = trunc nsw i64 %i to i32
  %l = select i1 %c, i32 %t, i32 %k
  %j = add nsw i64 %i, 1
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %l
}

; The next value of %i is an induction, too, which starts at 1.
; CHECK-LABEL: @last_match_next(
; CHECK:        %[[S1:.*]] = insertelement <4 x i32> poison, i32 1, i64 0
; CHECK-NEXT:   %[[S2:.*]] = insertelement <4 x i32> %[[S1]], i32 2, i64 1
; CHECK-NEXT:   %[[S3:.*]] = insertelement <4 x i32> %[[S2]], i32 3, i64 2
; CHECK-NEXT:   %[[S4:.*]] = insertelement <4 x i32> %[[S3]], i32 4, i64 3
; CHECK-NEXT:   %[[S5:.*]] = add <4 x i32> zeroinitializer, %[[S4]]
; CHECK:        %[[T:.*]] = phi <4 x i32> [ %[[S5]], %{{.*}} ]
; CHECK-NOT:    <4 x i64>
; CHECK:        %[[F:.*]] = freeze <4 x i1>
; CHECK-NEXT:   select <4 x i1> %[[F]], <4 x i32> %[[T]]
define i32 @last_match_next(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %k = phi i32 [ 0, %entry ], [ %l, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load i32, ptr %p
  %c = icmp slt i32 %x, 0
  %j = add nsw i64 %i, 1
  %t = trunc nsw i64 %j to i32
  %l = select i1 %c, i32 %t, i32 %k
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %l
}

; It is the least one if %i goes down.
; CHECK-LABEL: @last_match_down(
; CHECK:        phi <4 x i32> [ zeroinitializer, %{{.*}} ]
; CHECK:        icmp slt <4 x i32> %{{.*}}, zeroinitializer
; CHECK:        icmp slt <4 x i32>
; CHECK:        icmp slt <4 x i32>
define i32 @last_match_down(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %k = phi i32 [ 0, %entry ], [ %l, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load i32, ptr %p
  %c = icmp slt i32 %x, 0
  %t = trunc nsw i64 %i to i32
  %l = select i1 %c, i32 %t, i32 %k
  %j = add nsw i64 %i, -1
  %done = icmp eq i64 %j, -64
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %l
}

; No match gives 5, which is greater than the first %i.
; CHECK-LABEL: @last_match_above(
; CHECK-NOT:    <4 x i32>
define i32 @last_match_above(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %k = phi i32 [ 5, %entry ], [ %l, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load i32, ptr %p
  %c = icmp slt i32 %x, 0
  %t = trunc nsw i64 %i to i32
  %l = select i1 %c, i32 %t, i32 %k
  %j = add nsw i64 %i, 1
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %l
}

; Without nsw, a later %i may be less.
; CHECK-LABEL: @last_match_wraps(
; CHECK-NOT:    <4 x i32>
define i32 @last_match_wraps(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %k = phi i32 [ -1, %entry ], [ %l, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load i32, ptr %p
  %c = icmp slt i32 %x, 0
  %t = trunc nsw i64 %i to i32
  %l = select i1 %c, i32 %t, i32 %k
  %j = add nuw i64 %i, 1
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %l
}

; CHECK-LABEL: @last_match_cut(
; CHECK-NOT:    <4 x i32>
define i32 @last_match_cut(ptr %0) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %loop ]
  %k = phi i32 [ -1, %entry ], [ %l, %loop ]
  %p = getelementptr inbounds [4 x i8], ptr %0, i64 %i
  %x = load i32, ptr %p
  %c = icmp slt i32 %x, 0
  %t = trunc i64 %i to i32
  %l = select i1 %c, i32 %t, i32 %k
  %j = add nsw i64 %i, 1
  %done = icmp eq i64 %j, 64
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %l
}

; Vectors add numbers in another order. The start is added once.
; CHECK-LABEL: @unordered(
; CHECK:        %[[V6:.*]] = phi double [ %[[V38:.*]], %[[V37:.*]] ], [ %[[V9:.*]], %[[V4:.*]] ]
; CHECK:        %[[V9]] = fadd reassoc double %[[V6]], %[[V8:.*]]
; CHECK:        %[[V13:.*]] = phi double [ %[[V9]], %[[V4]] ], [ %[[V35:.*]], %[[V31:.*]] ]
; CHECK:        %[[V16:.*]] = insertelement <2 x double> splat (double -0.000000e+00), double 0.000000e+00, i64 0
; CHECK:        %[[V19:.*]] = phi <2 x double> [ %[[V16]], %[[V14:.*]] ], [ %[[V27:.*]], %[[V17:.*]] ]
; CHECK-NEXT:   %[[V20:.*]] = phi <2 x double> [ splat (double -0.000000e+00), %[[V14]] ], [ %[[V28:.*]], %[[V17]] ]
; CHECK:        %[[V27]] = fadd reassoc <2 x double> %[[V19]], %[[V24:.*]]
; CHECK-NEXT:   %[[V28]] = fadd reassoc <2 x double> %[[V20]], %[[V26:.*]]
; CHECK:        %[[V32:.*]] = fadd reassoc <2 x double> %[[V27]], %[[V28]]
; CHECK:        %[[V34:.*]] = fadd reassoc <2 x double> %[[V32]], %[[V33:.*]]
; CHECK-NEXT:   %[[V35]] = extractelement <2 x double> %[[V34]], i64 0
; CHECK:        %[[V38]] = phi double [ 0.000000e+00, %[[V2:.*]] ], [ %[[V35]], %[[V31]] ]
define double @unordered(ptr %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi double [ 0.0, %2 ], [ %t, %loop ]
  %p = getelementptr inbounds double, ptr %0, i64 %i
  %v = load double, ptr %p
  %t = fadd reassoc double %s, %v
  %j = add nuw i64 %i, 1
  %c = icmp eq i64 %j, %1
  br i1 %c, label %exit, label %loop
exit:
  ret double %t
}

; Only the sum, which vectors do not make faster.
; CHECK-LABEL: @ordered(
; CHECK-NOT:     <{{[0-9]+}} x
define double @ordered(ptr %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi double [ 0.0, %2 ], [ %t, %loop ]
  %p = getelementptr inbounds double, ptr %0, i64 %i
  %v = load double, ptr %p
  %t = fadd double %s, %v
  %j = add nuw i64 %i, 1
  %c = icmp eq i64 %j, %1
  br i1 %c, label %exit, label %loop
exit:
  ret double %t
}

; The operands are computed in vectors, the sums for one lane after the other. A
; product and sum is two ops, which do not get the tail marker as a flag.
; CHECK-LABEL: @in_order(
; CHECK:         call double @llvm.fmuladd
; CHECK:         phi double [ {{.*}} ], [ [[S2:%.*]], %[[MIDDLE:.*]] ]
; CHECK-NEXT:    ret double
; CHECK:         [[S0:%.*]] = phi double [ 1.000000e+00, %{{.*}} ], [ [[S2]], %{{.*}} ]
; CHECK:         [[X:%.*]] = fmul <2 x double>
; CHECK-NEXT:    [[X0:%.*]] = extractelement <2 x double> [[X]], i64 0
; CHECK-NEXT:    [[S1:%.*]] = fadd double [[X0]], [[S0]]
; CHECK-NEXT:    [[X1:%.*]] = extractelement <2 x double> [[X]], i64 1
; CHECK-NEXT:    [[S2]] = fadd double [[X1]], [[S1]]
; CHECK:       [[MIDDLE]]:
; CHECK:         phi double [ 1.000000e+00, %{{.*}} ], [ [[S2]], %[[MIDDLE]] ]
define double @in_order(ptr %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi double [ 1.0, %2 ], [ %t, %loop ]
  %p = getelementptr inbounds double, ptr %0, i64 %i
  %v = load double, ptr %p
  %w = fdiv double 1.0, %v
  %x = fdiv double 2.0, %w
  %y = fdiv double %x, 3.0
  %z = fdiv double %y, %v
  %t = tail call double @llvm.fmuladd.f64(double %z, double %v, double %s)
  %j = add nuw i64 %i, 1
  %c = icmp eq i64 %j, %1
  br i1 %c, label %exit, label %loop
exit:
  ret double %t
}

; The sum is the right operand.
; CHECK-LABEL: @in_order_reversed(
; CHECK:         [[S0:%.*]] = phi double [ 1.000000e+00, %{{.*}} ], [ [[S2:%.*]], %{{.*}} ]
; CHECK:         [[X0:%.*]] = extractelement <2 x double> {{.*}}, i64 0
; CHECK-NEXT:    [[S1:%.*]] = fsub double [[X0]], [[S0]]
; CHECK-NEXT:    [[X1:%.*]] = extractelement <2 x double> {{.*}}, i64 1
; CHECK-NEXT:    [[S2]] = fsub double [[X1]], [[S1]]
define double @in_order_reversed(ptr %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi double [ 1.0, %2 ], [ %t, %loop ]
  %p = getelementptr inbounds double, ptr %0, i64 %i
  %v = load double, ptr %p
  %w = fdiv double 1.0, %v
  %x = fdiv double 2.0, %w
  %y = fdiv double %x, 3.0
  %z = fdiv double %y, %v
  %t = fsub double %z, %s
  %j = add nuw i64 %i, 1
  %c = icmp eq i64 %j, %1
  br i1 %c, label %exit, label %loop
exit:
  ret double %t
}

; CHECK-LABEL: @small(
; CHECK-NOT:     <{{[0-9]+}} x
define i32 @small(ptr %0, i64 %1) minsize {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi i32 [ 7, %2 ], [ %t, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %v = load i32, ptr %p
  %t = add nsw i32 %s, %v
  %j = add nuw i64 %i, 1
  %c = icmp eq i64 %j, %1
  br i1 %c, label %exit, label %loop
exit:
  ret i32 %t
}

; #pragma clang loop vectorize(disable)
; CHECK-LABEL: @disabled(
; CHECK-NOT:     <{{[0-9]+}} x
define void @disabled(ptr %0) {
  br label %loop
loop:
  %i = phi i64 [ 0, %1 ], [ %j, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  store i32 7, ptr %p
  %j = add nuw i64 %i, 1
  %c = icmp eq i64 %j, 1024
  br i1 %c, label %exit, label %loop, !llvm.loop !0
exit:
  ret void
}
; Each iteration keeps what it stores for the next two. The loads before the loop
; are those of the first two iterations.
; CHECK-LABEL: @recurrence(
; CHECK:         [[A:%.*]] = load float, ptr {{.*}}, align 4
; CHECK:         [[B:%.*]] = load float, ptr {{.*}}, align 4
; CHECK:         [[TWO:%.*]] = phi float [ [[B]], {{.*}} ], [ [[ONE:%.*]], {{.*}} ]
; CHECK-NEXT:    [[ONE]] = phi float [ [[A]], {{.*}} ], [ [[V:%.*]], {{.*}} ]
; CHECK-NOT:     load
; CHECK:         [[V]] = fsub float [[ONE]], [[TWO]]
; CHECK-NEXT:    store float [[V]],
define void @recurrence(ptr %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %p0 = getelementptr float, ptr %0, i64 %i
  %p1 = getelementptr i8, ptr %p0, i64 4
  %p2 = getelementptr i8, ptr %p0, i64 8
  %a = load float, ptr %p1, align 4
  %b = load float, ptr %p0, align 4
  %v = fsub float %a, %b
  store float %v, ptr %p2, align 4
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, %1
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; No reuse: %1 may point to what the iteration stores or loads, before or after
; it, and a load costs as little as moving a value.
; CHECK-LABEL: @no_reuse(
; CHECK-NOT:     phi float [ %
define void @no_reuse(ptr %0, ptr %1, ptr noalias %2, i64 %3) {
  br label %loop
loop:
  %i = phi i64 [ 0, %4 ], [ %j, %loop ]
  %p0 = getelementptr float, ptr %0, i64 %i
  %p1 = getelementptr i8, ptr %p0, i64 4
  %q = getelementptr float, ptr %1, i64 %i
  %a = load float, ptr %p0, align 4
  %a1 = fadd float %a, 1.0
  store float %a1, ptr %p1, align 4
  store float 3.0, ptr %q, align 4
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, %3
  br i1 %c, label %loop, label %second
second:
  %k = phi i64 [ 0, %loop ], [ %l, %second ]
  %q0 = getelementptr float, ptr %1, i64 %k
  store float 3.0, ptr %q0, align 4
  %r0 = getelementptr float, ptr %0, i64 %k
  %r1 = getelementptr i8, ptr %r0, i64 4
  %b = load float, ptr %r0, align 4
  %b1 = fadd float %b, 1.0
  store float %b1, ptr %r1, align 4
  %l = add nuw i64 %k, 1
  %d = icmp ult i64 %l, %3
  br i1 %d, label %second, label %third
third:
  %m = phi i64 [ 0, %second ], [ %n, %third ]
  %h = phi float [ 0.0, %second ], [ %h1, %third ]
  %s0 = getelementptr float, ptr %2, i64 %m
  %s1 = getelementptr i8, ptr %s0, i64 4
  %e0 = load float, ptr %s0, align 4
  %e1 = load float, ptr %s1, align 4
  %e = fdiv float %e0, %e1
  %h1 = fdiv float %h, %e
  %n = add nuw i64 %m, 1
  %f = icmp ult i64 %n, %3
  br i1 %f, label %third, label %exit
exit:
  store float %h1, ptr %2
  ret void
}

; A store of one byte changes a part, and a value of another type has other bits.
; CHECK-LABEL: @overlapping(
; CHECK-NOT:     phi i32
define void @overlapping(ptr %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %p0 = getelementptr i32, ptr %0, i64 %i
  %p1 = getelementptr i8, ptr %p0, i64 4
  %p2 = getelementptr i8, ptr %p0, i64 6
  %a = load i32, ptr %p0, align 4
  %a1 = mul i32 %a, 5
  store i32 %a1, ptr %p1, align 4
  store i8 7, ptr %p2, align 1
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, %1
  br i1 %c, label %loop, label %second
second:
  %k = phi i64 [ 0, %loop ], [ %l, %second ]
  %r0 = getelementptr i32, ptr %0, i64 %k
  %r1 = getelementptr i8, ptr %r0, i64 4
  %b = load i32, ptr %r0, align 4
  %b1 = uitofp i32 %b to float
  store float %b1, ptr %r1, align 4
  %l = add nuw i64 %k, 1
  %d = icmp ult i64 %l, %1
  br i1 %d, label %second, label %exit
exit:
  ret void
}

; A volatile load and a call that may write.
; CHECK-LABEL: @not_again(
; CHECK-NOT:     phi i32
define void @not_again(ptr %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %p0 = getelementptr i32, ptr %0, i64 %i
  %p1 = getelementptr i8, ptr %p0, i64 4
  %a = load volatile i32, ptr %p0, align 4
  %a1 = mul i32 %a, 5
  store i32 %a1, ptr %p1, align 4
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, %1
  br i1 %c, label %loop, label %second
second:
  %k = phi i64 [ 0, %loop ], [ %l, %second ]
  %r0 = getelementptr i32, ptr %0, i64 %k
  %r1 = getelementptr i8, ptr %r0, i64 4
  %b = load i32, ptr %r0, align 4
  %b1 = mul i32 %b, 5
  store i32 %b1, ptr %r1, align 4
  call void @f()
  %l = add nuw i64 %k, 1
  %d = icmp ult i64 %l, %1
  br i1 %d, label %second, label %exit
exit:
  ret void
}

; Memory may get another type once it was read or written, so types do not allow
; that a store runs before what precedes it.
; CHECK-LABEL: @store_after_store(
; CHECK:         [[P:%.*]] = ptrtoint ptr %0 to i64
; CHECK-NEXT:    [[Q:%.*]] = ptrtoint ptr %1 to i64
; CHECK-NEXT:    [[D:%.*]] = sub i64 [[P]], [[Q]]
; CHECK-NEXT:    [[E:%.*]] = sub i64 [[D]], 1
; CHECK-NEXT:    icmp ult i64 [[E]], 31
define void @store_after_store(ptr %0, ptr %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %q = getelementptr inbounds float, ptr %1, i64 %i
  store float 2.0, ptr %q, !tbaa !5
  store i32 1, ptr %p, !tbaa !3
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, 64
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; CHECK-LABEL: @load_after_store(
; CHECK:         [[P:%.*]] = ptrtoint ptr %0 to i64
; CHECK-NEXT:    [[Q:%.*]] = ptrtoint ptr %1 to i64
; CHECK-NEXT:    [[D:%.*]] = sub i64 [[P]], [[Q]]
; CHECK-NEXT:    [[E:%.*]] = sub i64 [[D]], 1
; CHECK-NEXT:    icmp ult i64 [[E]], 31
define i32 @load_after_store(ptr %0, ptr %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi i32 [ 0, %2 ], [ %t, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %q = getelementptr inbounds float, ptr %1, i64 %i
  store float 2.0, ptr %q, !tbaa !5
  %v = load i32, ptr %p, !tbaa !3
  %t = add i32 %s, %v
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, 64
  br i1 %c, label %loop, label %exit
exit:
  ret i32 %t
}

; A load does not read a float that an earlier iteration stored.
; CHECK-LABEL: @store_after_load(
; CHECK-NOT:     ptrtoint
; CHECK:         load <4 x i32>
; CHECK-NOT:     ptrtoint
define i32 @store_after_load(ptr %0, ptr %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %s = phi i32 [ 0, %2 ], [ %t, %loop ]
  %p = getelementptr inbounds i32, ptr %0, i64 %i
  %q = getelementptr inbounds float, ptr %1, i64 %i
  %v = load i32, ptr %p, !tbaa !3
  store float 2.0, ptr %q, !tbaa !5
  %t = add i32 %s, %v
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, 64
  br i1 %c, label %loop, label %exit
exit:
  ret i32 %t
}

!0 = distinct !{!0, !1, !2}
!1 = !{!"llvm.loop.mustprogress"}
!2 = !{!"llvm.loop.vectorize.width", i32 1}

; The values after the loop are those of its last iteration.
; CHECK-LABEL: @only_counts(
; CHECK-NOT:     br i1
; CHECK:         [[A:%.*]] = mul i64 {{%.*}}, 3
; CHECK-NOT:     br i1
; CHECK:         ret void
define void @only_counts(i64 %0, i32 %1, ptr %2) {
  br label %loop
loop:
  %i = phi i64 [ 5, %3 ], [ %j, %loop ]
  %r = phi i32 [ %1, %3 ], [ %s, %loop ]
  %p = phi ptr [ %2, %3 ], [ %q, %loop ]
  %s = add i32 %r, 7
  %q = getelementptr i8, ptr %p, i64 12
  %m = mul i64 %i, 3
  %j = add nsw i64 %i, 1
  %c = icmp slt i64 %j, %0
  br i1 %c, label %loop, label %exit
exit:
  store i64 %m, ptr %q
  store i32 %s, ptr %p
  ret void
}

; The step of the store is mostly 1, so the vector loop is for that. Steps that
; are computed are not.
; CHECK-LABEL: @steps(
; CHECK:         getelementptr [4 x i8], ptr %{{.*}}, i64 %1
; CHECK:         store <4 x i32> splat (i32 7),
; CHECK:         [[A:%.*]] = freeze i64 %1
; CHECK-NEXT:    [[B:%.*]] = icmp ne i64 [[A]], 1
; CHECK-NEXT:    br i1 [[B]],
; CHECK-LABEL: @growing_step(
; CHECK-NOT:     freeze
define void @steps(ptr %0, i64 %1, i64 %2) {
  br label %loop
loop:
  %i = phi i64 [ 0, %3 ], [ %j, %loop ]
  %p = phi ptr [ %0, %3 ], [ %q, %loop ]
  store i32 7, ptr %p, align 4
  %q = getelementptr i32, ptr %p, i64 %1
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, %2
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
define void @growing_step(ptr %0, i64 %1, i64 %2) {
  %s = shl i64 %1, 1
  br label %loop
loop:
  %i = phi i64 [ 0, %3 ], [ %j, %loop ]
  %p = phi ptr [ %0, %3 ], [ %q, %loop ]
  store i32 7, ptr %p, align 4
  %q = getelementptr i32, ptr %p, i64 %s
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, %2
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; A sum of a variable is a reduction, and a loop without accesses stays.
; CHECK-LABEL: @no_step(
; CHECK-NOT:     freeze
; CHECK:         add <4 x i32>
define i32 @no_step(ptr %0, i32 %1, i64 %2) {
  br label %loop
loop:
  %i = phi i64 [ 0, %3 ], [ %j, %loop ]
  %s = phi i32 [ 0, %3 ], [ %t, %loop ]
  %p = getelementptr i32, ptr %0, i64 %i
  store i32 7, ptr %p, align 4
  %t = add i32 %s, %1
  %j = add nuw i64 %i, 1
  %c = icmp ult i64 %j, %2
  br i1 %c, label %loop, label %exit
exit:
  ret i32 %t
}
; CHECK-LABEL: @count_by(
; CHECK:         br i1
define i64 @count_by(i64 %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %j = add nuw i64 %i, %1
  %c = icmp ult i64 %j, %0
  br i1 %c, label %loop, label %exit
exit:
  ret i64 %j
}
; CHECK-LABEL: @only_steps(
; CHECK-NOT:     freeze
; CHECK:         ret i64
define i64 @only_steps(i64 %0, i64 %1) {
  br label %loop
loop:
  %i = phi i64 [ 0, %2 ], [ %j, %loop ]
  %r = phi i64 [ 0, %2 ], [ %s, %loop ]
  %s = xor i64 %r, %i
  %j = add nuw i64 %i, %1
  %c = icmp ult i64 %j, %0
  br i1 %c, label %loop, label %exit
exit:
  ret i64 %s
}

; The exit is the preheader too, and has no op but its branch.
; CHECK-LABEL: @endless(
; CHECK:         br label %[[P:.*]]
; CHECK:       [[P]]:
; CHECK:       [[E:.*]]:
; CHECK-NEXT:    br label %[[P]]
; CHECK:         store <4 x i32> zeroinitializer
; CHECK:         br i1 %{{.*}}, label %[[M:.*]], label
; CHECK:       [[M]]:
; CHECK-NEXT:    br label %[[E]]
define void @endless(ptr %0) {
  br label %outer
outer:
  br label %loop
loop:
  %i = phi i64 [ 0, %outer ], [ %j, %loop ]
  %p = getelementptr i32, ptr %0, i64 %i
  store i32 0, ptr %p
  %j = add i64 %i, 1
  %c = icmp ult i64 %j, 80
  br i1 %c, label %loop, label %outer
}

; It has an effect, or may not end.
; CHECK-LABEL: @more_than_counts(
; CHECK:         call void @f()
; CHECK:         br i1
; CHECK:         icmp ule
; CHECK:         br i1
; CHECK:         ret i32
define i32 @more_than_counts(i32 %0) {
  br label %loop
loop:
  %i = phi i32 [ 0, %1 ], [ %j, %loop ]
  call void @f()
  %j = add i32 %i, 1
  %c = icmp ult i32 %j, %0
  br i1 %c, label %loop, label %second
second:
  %k = phi i32 [ 0, %loop ], [ %l, %second ]
  %l = add i32 %k, 1
  %d = icmp ule i32 %k, %0
  br i1 %d, label %second, label %exit
exit:
  ret i32 %l
}
declare void @f()
!3 = !{!4, !4, i64 0}
!4 = !{!"int", !7, i64 0}
!5 = !{!6, !6, i64 0}
!6 = !{!"float", !7, i64 0}
!7 = !{!"char", !8, i64 0}
!8 = !{!"root"}

; An index of 32 bits that may wrap. The vector loop runs only if it does not: last iteration <= 2^32 - 1 - first index.
; CHECK-LABEL: @index_may_wrap(
; CHECK:         icmp ult i64 [[COUNT:%.*]], 8
; CHECK:         load <4 x i32>
; CHECK:         [[LAST:%.*]] = add i64 [[COUNT]], -1
; CHECK-NEXT:    [[FIRST:%.*]] = zext i32 %2 to i64
; CHECK-NEXT:    [[ROOM:%.*]] = sub i64 4294967295, [[FIRST]]
; CHECK-NEXT:    [[FAILS:%.*]] = icmp ugt i64 [[LAST]], [[ROOM]]
; CHECK-NEXT:    br i1 [[FAILS]]
define void @index_may_wrap(ptr noalias %0, ptr %1, i32 %2, i64 %3) {
  br label %l
l:
  %i = phi i64 [ 0, %4 ], [ %i1, %l ]
  %t = trunc i64 %i to i32
  %j = add i32 %t, %2
  %z = zext i32 %j to i64
  %p = getelementptr [4 x i8], ptr %1, i64 %z
  %v = load i32, ptr %p
  %q = getelementptr [4 x i8], ptr %0, i64 %i
  store i32 %v, ptr %q
  %i1 = add nuw i64 %i, 1
  %c = icmp ult i64 %i1, %3
  br i1 %c, label %l, label %e
e:
  ret void
}

; The index is %2 + 5 - 3 * i modulo 2^16.
; CHECK-LABEL: @index_may_wrap_down(
; CHECK:         icmp ult i64 [[COUNT:%.*]], 48
; CHECK:         [[LAST:%.*]] = add i64 [[COUNT]], -1
; CHECK-NEXT:    [[START:%.*]] = add i16 %2, 5
; CHECK-NEXT:    [[FIRST:%.*]] = zext i16 [[START]] to i64
; CHECK-NEXT:    [[LIMIT:%.*]] = udiv i64 [[FIRST]], 3
; CHECK-NEXT:    [[FAILS:%.*]] = icmp ugt i64 [[LAST]], [[LIMIT]]
; CHECK-NEXT:    br i1 [[FAILS]]
define i32 @index_may_wrap_down(ptr %0, ptr %1, i16 %2, i64 %3) {
  br label %l
l:
  %i = phi i64 [ 0, %4 ], [ %i1, %l ]
  %k = phi i16 [ %2, %4 ], [ %k1, %l ]
  %s = phi i32 [ 0, %4 ], [ %s1, %l ]
  %j = add i16 %k, 5
  %z = zext i16 %j to i64
  %p = getelementptr [4 x i8], ptr %1, i64 %z
  %v = load i32, ptr %p
  %v1 = mul i32 %v, %v
  %v2 = mul i32 %v1, %v
  %v3 = mul i32 %v2, %v
  %v4 = xor i32 %v3, %v
  %s1 = add i32 %s, %v4
  %k1 = add i16 %k, -3
  %i1 = add nuw i64 %i, 1
  %c = icmp ult i64 %i1, %3
  br i1 %c, label %l, label %e
e:
  ret i32 %s1
}

; The load does not read what the iteration before stored if %j wraps.
; CHECK-LABEL: @no_reuse_if_index_wraps(
; CHECK-NEXT:    br label
; CHECK:         phi i64
; CHECK-NEXT:    trunc i64
; CHECK:         load i32
define void @no_reuse_if_index_wraps(ptr %0, i32 %1, i64 %2) {
  br label %l
l:
  %i = phi i64 [ 0, %3 ], [ %i1, %l ]
  %t = trunc i64 %i to i32
  %j = add i32 %t, %1
  %z = zext i32 %j to i64
  %p = getelementptr [4 x i8], ptr %0, i64 %z
  %v = load i32, ptr %p
  %w = add i32 %v, 1
  %q = getelementptr i8, ptr %p, i64 4
  store i32 %w, ptr %q
  %i1 = add nuw i64 %i, 1
  %c = icmp ult i64 %i1, %2
  br i1 %c, label %l, label %e
e:
  ret void
}

; The index modulo 2^8 does not change: a step of 0 cannot be a divisor.
; CHECK-LABEL: @index_step_is_zero(
; CHECK-NEXT:    br label
define i32 @index_step_is_zero(ptr %0, i32 %1, i64 %2) {
  br label %l
l:
  %i = phi i64 [ 0, %3 ], [ %i1, %l ]
  %k = phi i32 [ %1, %3 ], [ %k1, %l ]
  %s = phi i32 [ 0, %3 ], [ %s1, %l ]
  %t = trunc i32 %k to i8
  %z = zext i8 %t to i64
  %p = getelementptr [4 x i8], ptr %0, i64 %z
  %q = getelementptr [4 x i8], ptr %p, i64 %i
  %v = load i32, ptr %q
  %s1 = add i32 %s, %v
  %k1 = add i32 %k, 256
  %i1 = add nuw i64 %i, 1
  %c = icmp ult i64 %i1, %2
  br i1 %c, label %l, label %e
e:
  ret i32 %s1
}

; The loop compares i + 1 + %2 with the bound.
; CHECK-LABEL: @offset_in_exit_test(
; CHECK-NEXT:    [[FIRST:%.*]] = add i32 %2, 1
; CHECK-NEXT:    [[LIMIT:%.*]] = add i32 %3, 1
; CHECK-NEXT:    icmp ult i32 [[FIRST]], [[LIMIT]]
; CHECK:         load <4 x i32>
define void @offset_in_exit_test(ptr noalias %0, ptr %1, i32 %2, i32 %3) {
  br label %l
l:
  %i = phi i32 [ 0, %4 ], [ %i1, %l ]
  %k = phi i64 [ 0, %4 ], [ %k1, %l ]
  %p = getelementptr [4 x i8], ptr %1, i64 %k
  %v = load i32, ptr %p
  %q = getelementptr [4 x i8], ptr %0, i64 %k
  store i32 %v, ptr %q
  %k1 = add nuw i64 %k, 1
  %i1 = add i32 %i, 1
  %x = add i32 %2, %i1
  %c = icmp ule i32 %x, %3
  br i1 %c, label %l, label %e
e:
  ret void
}

; i + 2 does not wrap, but i + 2 + %2 may, and jump over the bound.
; CHECK-LABEL: @offset_and_step_2(
; CHECK-NEXT:    br label
define void @offset_and_step_2(ptr noalias %0, ptr %1, i32 %2, i32 %3) {
  br label %l
l:
  %i = phi i32 [ 0, %4 ], [ %i1, %l ]
  %k = phi i64 [ 0, %4 ], [ %k1, %l ]
  %p = getelementptr [4 x i8], ptr %1, i64 %k
  %v = load i32, ptr %p
  %q = getelementptr [4 x i8], ptr %0, i64 %k
  store i32 %v, ptr %q
  %k1 = add nuw i64 %k, 1
  %i1 = add nuw i32 %i, 2
  %x = add i32 %i1, %2
  %c = icmp ult i32 %x, %3
  br i1 %c, label %l, label %e
e:
  ret void
}

; The loop does not end if %1 is the greatest number, so its result cannot be computed without it.
; CHECK-LABEL: @offset_and_no_end(
; CHECK-NEXT:    br label
define i32 @offset_and_no_end(i32 %0, i32 %1) {
  br label %l
l:
  %i = phi i32 [ 0, %2 ], [ %i1, %l ]
  %i1 = add nuw i32 %i, 1
  %x = add i32 %i1, %0
  %c = icmp ule i32 %x, %1
  br i1 %c, label %l, label %e
e:
  ret i32 %i
}

; A maximum as a reduction, and a minimum of other values, both as ops.
; CHECK-LABEL: @min_max_ops(
; CHECK:         [[V:%.*]] = load <4 x i32>
; CHECK:         icmp sgt <4 x i32>
; CHECK:         icmp slt <4 x i32> [[V]], splat (i32 9)
; CHECK:         extractelement <4 x i32>
define i32 @min_max_ops(ptr noalias %0, ptr %1, i64 %2) {
  br label %l
l:
  %i = phi i64 [ 0, %3 ], [ %i1, %l ]
  %m = phi i32 [ -7, %3 ], [ %m1, %l ]
  %p = getelementptr [4 x i8], ptr %1, i64 %i
  %v = load i32, ptr %p
  %m1 = call i32 @llvm.smax.i32(i32 %v, i32 %m)
  %w = call i32 @llvm.smin.i32(i32 %v, i32 9)
  %q = getelementptr [4 x i8], ptr %0, i64 %i
  store i32 %w, ptr %q
  %i1 = add nuw i64 %i, 1
  %c = icmp ult i64 %i1, %2
  br i1 %c, label %l, label %e
e:
  ret i32 %m1
}
declare i32 @llvm.smin.i32(i32, i32)
declare i32 @llvm.smax.i32(i32, i32)
