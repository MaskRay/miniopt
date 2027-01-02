; RUN: miniopt -verify -passes=instcombine -S %s -o - | FileCheck %s

@g = global [4 x i32] zeroinitializer

declare void @use(i32)
declare void @use1(i1)
declare void @usef(double)
declare void @usep(ptr)

; CHECK-LABEL: @arithmetic
; CHECK-NEXT:  %2 = add i32 %0, 7
; CHECK-NEXT:  call void @use(i32 %2)
; CHECK-NEXT:  %3 = add nsw i32 %0, -3
; CHECK-NEXT:  call void @use(i32 %3)
; CHECK-NEXT:  %4 = add nuw nsw i32 %0, 3
; CHECK-NEXT:  call void @use(i32 %4)
; CHECK-NEXT:  %5 = add i32 %0, -2147483647
; CHECK-NEXT:  call void @use(i32 %5)
; CHECK-NEXT:  %6 = add i32 %0, -2147483648
; CHECK-NEXT:  call void @use(i32 %6)
; CHECK-NEXT:  %7 = shl nsw i32 %0, 1
; CHECK-NEXT:  call void @use(i32 %7)
; CHECK-NEXT:  %8 = shl nuw nsw i32 %0, 3
; CHECK-NEXT:  call void @use(i32 %8)
; CHECK-NEXT:  %9 = shl nuw i32 %0, 31
; CHECK-NEXT:  call void @use(i32 %9)
; CHECK-NEXT:  %10 = lshr exact i32 %0, 3
; CHECK-NEXT:  call void @use(i32 %10)
; CHECK-NEXT:  %11 = and i32 %0, 7
; CHECK-NEXT:  call void @use(i32 %11)
; CHECK-NEXT:  %12 = sdiv i32 %0, 8
; CHECK-NEXT:  call void @use(i32 %12)
; CHECK-NEXT:  ret void
define void @arithmetic(i32 %0) {
  %a1 = add i32 %0, 3
  %a = add i32 4, %a1
  call void @use(i32 %a)
  %b = sub nuw nsw i32 %0, 3
  call void @use(i32 %b)
  %c1 = add nuw nsw i32 %0, 1
  %c = add nuw nsw i32 %c1, 2
  call void @use(i32 %c)
  %d1 = add nuw nsw i32 %0, 2147483647
  %d = add nsw i32 %d1, 2
  call void @use(i32 %d)
  %e = sub nsw i32 %0, -2147483648
  call void @use(i32 %e)
  %f = add nsw i32 %0, %0
  call void @use(i32 %f)
  %g = mul nuw nsw i32 %0, 8
  call void @use(i32 %g)
  %h = mul nuw nsw i32 %0, -2147483648
  call void @use(i32 %h)
  %i = udiv exact i32 %0, 8
  call void @use(i32 %i)
  %j = urem i32 %0, 8
  call void @use(i32 %j)
  %k = sdiv i32 %0, 8
  call void @use(i32 %k)
  ret void
}

; CHECK-LABEL: @shifts
; CHECK-NEXT:  %2 = lshr i8 %0, 5
; CHECK-NEXT:  %3 = ashr i8 %0, 7
; CHECK-NEXT:  %4 = and i8 %0, 31
; CHECK-NEXT:  %5 = and i8 %0, -8
; CHECK-NEXT:  %6 = shl i8 %0, 6
; CHECK-NEXT:  %7 = shl i8 %6, 6
define i8 @shifts(i8 %0) {
  %a1 = lshr exact i8 %0, 2
  %a = lshr i8 %a1, 3
  %b1 = ashr i8 %0, 6
  %b = ashr i8 %b1, 6
  %c1 = shl i8 %0, 3
  %c = lshr i8 %c1, 3
  %d1 = ashr i8 %0, 3
  %d = shl i8 %d1, 3
  %e1 = shl i8 %0, 6
  %e = shl i8 %e1, 6
  %f = mul i8 %a, %b
  %g = mul i8 %f, %c
  %h = mul i8 %g, %d
  %i = mul i8 %h, %e
  ret i8 %i
}

; CHECK-LABEL: @casts
; CHECK-NEXT:  %3 = zext i8 %0 to i64
; CHECK-NEXT:  %4 = zext i8 %0 to i64
; CHECK-NEXT:  %5 = sext i8 %0 to i64
; CHECK-NEXT:  %6 = zext i8 %0 to i64
; CHECK-NEXT:  %7 = trunc i8 %0 to i4
; CHECK-NEXT:  %8 = zext i4 %7 to i64
; CHECK-NEXT:  %9 = and i64 %1, 65535
define i64 @casts(i8 %0, i64 %1) {
  %a1 = zext i8 %0 to i32
  %a = zext i32 %a1 to i64
  %b = sext i32 %a1 to i64
  %c1 = sext i8 %0 to i32
  %c = sext i32 %c1 to i64
  %d1 = and i32 %a1, 511
  %d = zext i32 %d1 to i64
  %f1 = trunc i32 %c1 to i4
  %f = zext i4 %f1 to i64
  %g1 = trunc i64 %1 to i16
  %g = zext i16 %g1 to i64
  %m = mul i64 %a, %b
  %n = mul i64 %m, %c
  %o = mul i64 %n, %d
  %q = mul i64 %o, %f
  %r = mul i64 %q, %g
  ret i64 %r
}

; CHECK-LABEL: @compare
; CHECK-NEXT:  icmp slt i32 %0, 6
; CHECK:       icmp ugt i32 %0, 4
; CHECK:       icmp eq i32 %0, 0
; CHECK:       icmp ne i32 %0, 0
; CHECK:       icmp sgt i32 %0, 5
; CHECK:       icmp eq i32 %0, 4
; CHECK:       icmp eq i32 %0, 6
; CHECK:       icmp eq i32 %0, 2
; CHECK:       icmp slt i32 %0, 3
; CHECK:       icmp ult i32 {{.*}}, 5
; CHECK:       icmp ult i32 {{.*}}, 3
; CHECK:       icmp eq i32 %0, %1
; CHECK:       icmp ult i8 %2, %3
; CHECK:       icmp ult i8 %2, %3
; CHECK:       icmp slt i8 %2, %3
; CHECK:       icmp ult i8 %2, -56
; CHECK:       icmp sgt i8 %2, -3
; CHECK:       icmp sgt i32 {{.*}}, 200
define void @compare(i32 %0, i32 %1, i8 %2, i8 %3) {
  %a = icmp sle i32 %0, 5
  call void @use1(i1 %a)
  %b = icmp uge i32 %0, 5
  call void @use1(i1 %b)
  %c = icmp ult i32 %0, 1
  call void @use1(i1 %c)
  %d = icmp ugt i32 %0, 0
  call void @use1(i1 %d)
  %e = icmp slt i32 5, %0
  call void @use1(i1 %e)
  %f1 = add i32 %0, 3
  %f = icmp eq i32 %f1, 7
  call void @use1(i1 %f)
  %g1 = xor i32 %0, 3
  %g = icmp eq i32 %g1, 5
  call void @use1(i1 %g)
  %h1 = sub i32 9, %0
  %h = icmp eq i32 %h1, 7
  call void @use1(i1 %h)
  %i1 = add nsw i32 %0, 2
  %i = icmp slt i32 %i1, 5
  call void @use1(i1 %i)
  ; The flag is about signed numbers; then the difference would wrap.
  %j = icmp ult i32 %i1, 5
  call void @use1(i1 %j)
  %k1 = add nuw i32 %0, 5
  %k = icmp ult i32 %k1, 3
  call void @use1(i1 %k)
  %l1 = sub i32 %0, %1
  %l = icmp eq i32 %l1, 0
  call void @use1(i1 %l)
  %x = zext i8 %2 to i32
  %y = zext i8 %3 to i32
  %m = icmp slt i32 %x, %y
  call void @use1(i1 %m)
  %v = sext i8 %2 to i32
  %w = sext i8 %3 to i32
  %n = icmp ult i32 %v, %w
  call void @use1(i1 %n)
  %o = icmp slt i32 %v, %w
  call void @use1(i1 %o)
  %p = icmp slt i32 %x, 200
  call void @use1(i1 %p)
  %q = icmp sgt i32 %v, -3
  call void @use1(i1 %q)
  %r = icmp sgt i32 %v, 200
  call void @use1(i1 %r)
  ret void
}

; Constants that do not fit, flags that are missing.
; CHECK-LABEL: @mismatch
; CHECK:       lshr i32 {{.*}}, 2
; CHECK:       or i32 {{.*}}, 256
; CHECK:       icmp slt i32 {{.*}}, 5
; CHECK:       icmp eq ptr
; CHECK:       fsub double +inf, +inf
define void @mismatch(i32 %0, i8 %1, ptr %2, i64 %3, i64 %4) {
  %a1 = shl i32 %0, 3
  %a = lshr i32 %a1, 2
  call void @use(i32 %a)
  %b1 = zext i8 %1 to i32
  %b = or i32 %b1, 256
  call void @use(i32 %b)
  %c1 = add i32 %0, 2
  %c = icmp slt i32 %c1, 5
  call void @use1(i1 %c)
  %d1 = getelementptr inbounds i32, ptr %2, i64 %3
  %d2 = getelementptr inbounds i64, ptr %2, i64 %4
  %d = icmp eq ptr %d1, %d2
  call void @use1(i1 %d)
  %e = fsub double 0x7FF0000000000000, 0x7FF0000000000000
  call void @usef(double %e)
  ret void
}

; Phis, selects and conditions of one bit.
; CHECK-LABEL: @bool
; CHECK:       phi i1 [ true, {{.*}} ], [ false, {{.*}} ]
; CHECK:       %[[S:.*]] = xor i1 %0, true
; CHECK-NEXT:  call void @use1(i1 %[[S]])
; CHECK-NEXT:  %[[N:.*]] = icmp sge i32 %1, %2
; CHECK-NEXT:  call void @use1(i1 %[[N]])
; CHECK-NEXT:  %[[O:.*]] = fcmp uge double %3, %4
; CHECK-NEXT:  call void @use1(i1 %[[O]])
; CHECK-NEXT:  zext i1 %0 to i32
; CHECK-NEXT:  call
; CHECK-NEXT:  sext i1 %0 to i32
; CHECK-NEXT:  call
; CHECK-NEXT:  %[[T:.*]] = xor i1 %0, true
; CHECK-NEXT:  zext i1 %[[T]] to i32
; CHECK-NEXT:  call
; CHECK-NEXT:  select i1 %0, i32 %2, i32 %1
; CHECK-NEXT:  call
; CHECK-NEXT:  br i1 %0, label %[[F:.*]], label %[[E:.*]], !prof ![[SWAPPED:[0-9]+]]
; CHECK:       [[E]]:
; CHECK-NEXT:  call void @use(i32 1)
define void @bool(i1 %0, i32 %1, i32 %2, double %3, double %4) {
  br i1 %0, label %a, label %b
a:
  call void @use(i32 0)
  br label %b
b:
  %p = phi i32 [ 5, %a ], [ 9, %5 ]
  %c = icmp slt i32 %p, 7
  call void @use1(i1 %c)
  %s = select i1 %0, i32 3, i32 4
  %d = icmp eq i32 %s, 4
  call void @use1(i1 %d)
  %l = icmp slt i32 %1, %2
  %n = xor i1 %l, true
  call void @use1(i1 %n)
  %m = fcmp olt double %3, %4
  %o = icmp eq i1 %m, false
  call void @use1(i1 %o)
  %z = select i1 %0, i32 1, i32 0
  call void @use(i32 %z)
  %y = select i1 %0, i32 -1, i32 0
  call void @use(i32 %y)
  %x = select i1 %0, i32 0, i32 1
  call void @use(i32 %x)
  %not = xor i1 %0, true
  %w = select i1 %not, i32 %1, i32 %2
  call void @use(i32 %w)
  br i1 %not, label %e, label %f, !prof !0
e:
  call void @use(i32 1)
  ret void
f:
  ret void
}

; The comparison has another use, and changing the branch would drop !unpredictable.
; CHECK-LABEL: @keep
; CHECK:       [[C:%.*]] = icmp slt i32 %0, %1
; CHECK:       [[N:%.*]] = xor i1 [[C]], true
; CHECK:       br i1 [[N]]
define void @keep(i32 %0, i32 %1) {
  %c = icmp slt i32 %0, %1
  call void @use1(i1 %c)
  %n = xor i1 %c, true
  br i1 %n, label %e, label %f, !unpredictable !1
e:
  call void @use(i32 1)
  ret void
f:
  ret void
}

; CHECK-LABEL: @pointers
; CHECK-NEXT:  %4 = getelementptr inbounds i8, ptr %0, i64 12
; CHECK-NEXT:  call void @usep(ptr %4)
; CHECK-NEXT:  %5 = getelementptr i8, ptr %0, i64 12
; CHECK-NEXT:  call void @usep(ptr %5)
; CHECK-NEXT:  call void @usep(ptr getelementptr {{.*}}(i8, ptr @g, i64 8))
; CHECK-NEXT:  icmp eq i64 %1, 0
; CHECK-NEXT:  call
; CHECK-NEXT:  icmp ne i64 %1, %2
; CHECK-NEXT:  call
; CHECK:       icmp eq ptr
; CHECK:       getelementptr i8, ptr %0, i64 4
define void @pointers(ptr %0, i64 %1, i64 %2) {
  %a1 = getelementptr inbounds i32, ptr %0, i64 1
  %a = getelementptr inbounds i64, ptr %a1, i64 1
  call void @usep(ptr %a)
  %b1 = getelementptr nusw i32, ptr %0, i64 1
  %b = getelementptr inbounds i64, ptr %b1, i64 1
  call void @usep(ptr %b)
  %c1 = getelementptr inbounds i32, ptr @g, i64 1
  %c = getelementptr inbounds i32, ptr %c1, i64 1
  call void @usep(ptr %c)
  %x = getelementptr inbounds i32, ptr %0, i64 %1
  %y = getelementptr nusw i32, ptr %0, i64 %2
  %d = icmp eq ptr %0, %x
  call void @use1(i1 %d)
  %e = icmp ne ptr %x, %y
  call void @use1(i1 %e)
  %z = getelementptr i32, ptr %0, i64 %1
  %f = icmp eq ptr %z, %0
  call void @use1(i1 %f)
  ; 2^64 + 4 bytes.
  %h = getelementptr i32, ptr %0, i64 4611686018427387905
  call void @usep(ptr %h)
  ret void
}

; CHECK-LABEL: @memory
; CHECK-NEXT:  [[V:%.*]] = load i64, ptr %1, align 4
; CHECK-NEXT:  store i64 [[V]], ptr %0, align 8
; CHECK-NEXT:  call void @llvm.memcpy{{.*}}, i64 3, i1 false)
; CHECK-NEXT:  call void @llvm.memcpy{{.*}}, i64 4, i1 true)
; CHECK-NEXT:  store volatile i32 poison
; CHECK-NEXT:  ret void
define void @memory(ptr %0, ptr %1) {
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %0, ptr align 4 %1, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %1, i64 0, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %1, i64 3, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %1, i64 4, i1 true)
  store i32 poison, ptr %0
  store volatile i32 poison, ptr %0
  ret void
}
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

; -1 as an unsigned number; 0/0 stays, its bits are not fixed; X + 0.0 is not X.
; CHECK-LABEL: @float
; CHECK-NEXT:  call void @usef(double 5.000000e-01)
; CHECK-NEXT:  uitofp i64 -1 to double
; CHECK-NEXT:  call
; CHECK-NEXT:  fdiv double 0.000000e+00, 0.000000e+00
; CHECK-NEXT:  call
; CHECK-NEXT:  fadd double %0, 0.000000e+00
; CHECK-NEXT:  call
; CHECK-NEXT:  call void @usef(double %0)
; CHECK-NEXT:  call void @use1(i1 true)
; CHECK-NEXT:  call void @use1(i1 false)
define void @float(double %0) {
  %a1 = sitofp i32 -1 to double
  %a = fadd double %a1, 1.5
  call void @usef(double %a)
  %b = uitofp i64 -1 to double
  call void @usef(double %b)
  %c = fdiv double 0.0, 0.0
  call void @usef(double %c)
  %d = fadd double %0, 0.0
  call void @usef(double %d)
  %e1 = fadd double %0, -0.0
  %e2 = fsub double %e1, 0.0
  %e = fmul double 1.0, %e2
  call void @usef(double %e)
  %f = fcmp ult double 1.0, 2.0
  call void @use1(i1 %f)
  %g = fcmp ogt double 1.0, 1.0
  call void @use1(i1 %g)
  ret void
}

!0 = !{!"branch_weights", i32 1, i32 3}
!1 = !{}

; NaN is unordered with everything. Nothing is greater than +inf or less than -inf.
; CHECK-LABEL: @compare_nan_inf(
; CHECK-NEXT:  call void @use1(i1 false)
; CHECK-NEXT:  call void @use1(i1 true)
; CHECK-NEXT:  call void @use1(i1 false)
; CHECK-NEXT:  call void @use1(i1 true)
; CHECK-NEXT:  call void @use1(i1 false)
; CHECK-NEXT:  call void @use1(i1 true)
; CHECK-NEXT:  [[G:%.*]] = fcmp olt double %0, +inf
; CHECK-NEXT:  call void @use1(i1 [[G]])
; CHECK-NEXT:  [[H:%.*]] = fcmp ole double %0, +inf
; CHECK-NEXT:  call void @use1(i1 [[H]])
; CHECK-NEXT:  ret void
define void @compare_nan_inf(double %0, float %1) {
  %a = fcmp one double %0, 0x7FF8000000000000
  call void @use1(i1 %a)
  %b = fcmp ult float 0x7FF8000000000000, %1
  call void @use1(i1 %b)
  %c = fcmp ogt double %0, 0x7FF0000000000000
  call void @use1(i1 %c)
  %d = fcmp uge double 0x7FF0000000000000, %0
  call void @use1(i1 %d)
  %e = fcmp olt float %1, 0xFFF0000000000000
  call void @use1(i1 %e)
  %f = fcmp ule float 0xFFF0000000000000, %1
  call void @use1(i1 %f)
  %g = fcmp olt double %0, 0x7FF0000000000000
  call void @use1(i1 %g)
  %h = fcmp ole double %0, 0x7FF0000000000000
  call void @use1(i1 %h)
  ret void
}

; pow (X, 2) may set errno.
; CHECK-LABEL: @power
; CHECK-NEXT:  [[S:%.*]] = fmul double %0, %0
; CHECK-NEXT:  [[E:%.*]] = call double @pow(double %0, double 2.000000e+00)
; CHECK-NEXT:  [[C:%.*]] = call double @pow(double %0, double 3.000000e+00)
; CHECK-NEXT:  [[N:%.*]] = call double @pow(double 1.000000e+00, double %0) #
; CHECK-NEXT:  [[F:%.*]] = call float @powf(float 1.000000e+00, float 2.000000e+00)
; CHECK-NEXT:  call void @seven(double [[S]], double [[E]], double [[C]], double [[N]], double 1.000000e+00, double 1.000000e+00, double %0)
define void @power(double %0) {
  %s = call double @pow(double %0, double 2.0) memory(none)
  %e = call double @pow(double %0, double 2.0)
  %c = call double @pow(double %0, double 3.0)
  %n = call double @pow(double 1.0, double %0) nobuiltin
  %f = call float @powf(float 1.0, float 2.0)
  %a = call double @pow(double 1.0, double %0)
  %b = call double @pow(double %0, double -0.0)
  %d = call double @pow(double %0, double 1.0)
  call void @seven(double %s, double %e, double %c, double %n, double %a, double %b, double %d)
  ret void
}
declare double @pow(double, double)
declare float @powf(float, float)
declare void @seven(double, double, double, double, double, double, double)

; The function may flush the denormal to 0.
; CHECK-LABEL: @denormal
; CHECK-NEXT:  fmul float
; CHECK-NEXT:  fcmp oeq float
; CHECK-NEXT:  fpext float
define float @denormal(ptr %0) denormal_fpenv(float: preservesign) {
  %2 = fmul float 0x36A0000000000000, 2.0e30
  %3 = fcmp oeq float 0x36A0000000000000, 0.0
  %4 = fpext float 0x36A0000000000000 to double
  store i1 %3, ptr %0
  store double %4, ptr %0
  ret float %2
}

; The last use of %2 goes with %3, an operand of %4 like %2.
; CHECK-LABEL: @dead_chain
; CHECK-NEXT:  ret i32 %0
define i32 @dead_chain(i32 %0) {
  %2 = add i32 %0, 1
  %3 = mul i32 %2, %2
  %4 = add i32 %3, %2
  ret i32 %0
}

; Logic moves into the small type if no other op needs the wide one.
; CHECK-LABEL: @narrow_logic
; CHECK-NEXT:  [[A:%.*]] = xor i8 %0, %1
; CHECK-NEXT:  [[B:%.*]] = zext i8 [[A]] to i32
; CHECK-NEXT:  call void @use(i32 [[B]])
; CHECK-NEXT:  [[C:%.*]] = and i8 %0, -16
; CHECK-NEXT:  [[D:%.*]] = zext i8 [[C]] to i32
; CHECK-NEXT:  call void @use(i32 [[D]])
; CHECK-NEXT:  [[E:%.*]] = zext i8 %0 to i32
; CHECK-NEXT:  call void @use(i32 [[E]])
; CHECK-NEXT:  or i32 [[E]], 1
define void @narrow_logic(i8 %0, i8 %1) {
  %a1 = zext i8 %0 to i32
  %a2 = zext i8 %1 to i32
  %a = xor i32 %a1, %a2
  call void @use(i32 %a)
  %b1 = zext i8 %0 to i32
  %b = and i32 %b1, 240
  call void @use(i32 %b)
  %c1 = zext i8 %0 to i32
  call void @use(i32 %c1)
  %c = or i32 %c1, 1
  call void @use(i32 %c)
  ret void
}

; The constant leaves the index if the sum does not wrap. The part before it
; stays in bounds if both go up.
; CHECK-LABEL: @split_offset
; CHECK-NEXT:  [[A:%.*]] = and i32 %1, 255
; CHECK-NEXT:  [[B:%.*]] = zext i32 [[A]] to i64
; CHECK-NEXT:  [[C:%.*]] = getelementptr inbounds nuw [4 x i8], ptr %0, i64 [[B]]
; CHECK-NEXT:  [[D:%.*]] = getelementptr inbounds nuw i8, ptr [[C]], i64 1024
; CHECK-NEXT:  call void @usep(ptr [[D]])
; CHECK-NEXT:  [[E:%.*]] = add i32 %1, 256
; CHECK-NEXT:  [[F:%.*]] = zext i32 [[E]] to i64
; CHECK-NEXT:  getelementptr inbounds [4 x i8], ptr %0, i64 [[F]]
; CHECK-NEXT:  call
; CHECK-NEXT:  [[G:%.*]] = sext i32 %1 to i64
; CHECK-NEXT:  [[H:%.*]] = getelementptr [4 x i8], ptr %0, i64 [[G]]
; CHECK-NEXT:  [[I:%.*]] = getelementptr i8, ptr [[H]], i64 -4
; CHECK-NEXT:  call void @usep(ptr [[I]])
; CHECK-NEXT:  [[J:%.*]] = add i32 %1, -1
; CHECK-NEXT:  [[K:%.*]] = sext i32 [[J]] to i64
; CHECK-NEXT:  getelementptr inbounds [4 x i8], ptr %0, i64 [[K]]
; CHECK-NEXT:  call
; CHECK-NEXT:  [[L:%.*]] = getelementptr [4 x i8], ptr %0, i64 %2
; CHECK-NEXT:  [[M:%.*]] = getelementptr i8, ptr [[L]], i64 8
; CHECK-NEXT:  call void @usep(ptr [[M]])
; CHECK-NEXT:  [[N:%.*]] = lshr i64 %2, 3
; CHECK-NEXT:  [[O:%.*]] = getelementptr inbounds [4 x i8], ptr %0, i64 [[N]]
; CHECK-NEXT:  [[P:%.*]] = getelementptr inbounds i8, ptr [[O]], i64 8
; CHECK-NEXT:  call void @usep(ptr [[P]])
; CHECK-NEXT:  [[Q:%.*]] = zext i8 %3 to i32
; CHECK-NEXT:  add i32 [[Q]], -96
; CHECK-NEXT:  zext
; CHECK-NEXT:  getelementptr
; CHECK-NEXT:  call
; CHECK-NEXT:  [[R:%.*]] = and i32 %1, 7
; CHECK-NEXT:  [[S:%.*]] = sext i32 [[R]] to i64
; CHECK-NEXT:  [[T:%.*]] = getelementptr [4 x i8], ptr %0, i64 [[S]]
; CHECK-NEXT:  getelementptr i8, ptr [[T]], i64 -4
; CHECK-NEXT:  call
; CHECK-NEXT:  [[U:%.*]] = lshr i64 %2, 1
; CHECK-NEXT:  [[V:%.*]] = getelementptr [4 x i8], ptr %0, i64 [[U]]
; CHECK-NEXT:  getelementptr i8, ptr [[V]], i64 8
; CHECK-NEXT:  call
; CHECK-NEXT:  [[W:%.*]] = add nsw i32 %1, 9
; CHECK-NEXT:  call void @use(i32 [[W]])
; CHECK-NEXT:  [[X:%.*]] = sext i32 [[W]] to i64
; CHECK-NEXT:  getelementptr inbounds [4 x i8], ptr %0, i64 [[X]]
; CHECK-NEXT:  call
; CHECK-NEXT:  [[Z:%.*]] = add nsw i32 %1, 5
; CHECK-NEXT:  [[Y:%.*]] = sext i32 [[Z]] to i64
; CHECK-NEXT:  getelementptr inbounds [4 x i8], ptr %0, i64 [[Y]]
; CHECK-NEXT:  call
; CHECK-NEXT:  getelementptr inbounds [2 x i8], ptr %0, i64 [[Y]]
define void @split_offset(ptr %0, i32 %1, i64 %2, i8 %3) {
  %a1 = and i32 %1, 255
  %a2 = add i32 %a1, 256
  %a3 = zext i32 %a2 to i64
  %a = getelementptr inbounds nuw [4 x i8], ptr %0, i64 %a3
  call void @usep(ptr %a)
  %b1 = add i32 %1, 256
  %b2 = zext i32 %b1 to i64
  %b = getelementptr inbounds [4 x i8], ptr %0, i64 %b2
  call void @usep(ptr %b)
  %c1 = add nsw i32 %1, -1
  %c2 = sext i32 %c1 to i64
  %c = getelementptr inbounds [4 x i8], ptr %0, i64 %c2
  call void @usep(ptr %c)
  %d1 = add i32 %1, -1
  %d2 = sext i32 %d1 to i64
  %d = getelementptr inbounds [4 x i8], ptr %0, i64 %d2
  call void @usep(ptr %d)
  %e1 = add nsw i64 %2, 2
  %e = getelementptr inbounds [4 x i8], ptr %0, i64 %e1
  call void @usep(ptr %e)
  %f1 = lshr i64 %2, 3
  %f2 = add nsw i64 %f1, 2
  %f = getelementptr inbounds [4 x i8], ptr %0, i64 %f2
  call void @usep(ptr %f)
  %g1 = zext i8 %3 to i32
  %g2 = add i32 %g1, -96
  %g3 = zext i32 %g2 to i64
  %g = getelementptr inbounds [4 x i8], ptr %0, i64 %g3
  call void @usep(ptr %g)
  %h1 = and i32 %1, 7
  %h2 = add nsw i32 %h1, -1
  %h3 = sext i32 %h2 to i64
  %h = getelementptr inbounds [4 x i8], ptr %0, i64 %h3
  call void @usep(ptr %h)
  %i1 = lshr i64 %2, 1
  %i2 = add i64 %i1, 2
  %i = getelementptr inbounds [4 x i8], ptr %0, i64 %i2
  call void @usep(ptr %i)
  %j1 = add nsw i32 %1, 9
  call void @use(i32 %j1)
  %j2 = sext i32 %j1 to i64
  %j = getelementptr inbounds [4 x i8], ptr %0, i64 %j2
  call void @usep(ptr %j)
  %k1 = add nsw i32 %1, 5
  %k2 = sext i32 %k1 to i64
  %k = getelementptr inbounds [4 x i8], ptr %0, i64 %k2
  call void @usep(ptr %k)
  %l = getelementptr inbounds [2 x i8], ptr %0, i64 %k2
  call void @usep(ptr %l)
  ret void
}

; A common op moves below the phi, which must not take over a constant, a second
; operand, an operand of another type, or an op with other users, flags or scale.
; CHECK-LABEL: @sink
; CHECK-NEXT:  br i1 %0, label %[[A:.*]], label %[[B:.*]]
; CHECK:       [[X:%.*]] = phi i32 [ %1, %[[A]] ], [ %2, %[[B]] ]
; CHECK-NEXT:  phi i32 [ [[C1:%.*]], %[[A]] ], [ [[C2:%.*]], %[[B]] ]
; CHECK-NEXT:  phi i32 [ [[T1:%.*]], %[[A]] ], [ [[T2:%.*]], %[[B]] ]
; CHECK-NEXT:  phi i32 [ [[U1:%.*]], %[[A]] ], [ [[U2:%.*]], %[[B]] ]
; CHECK-NEXT:  phi i32 [ [[F1:%.*]], %[[A]] ], [ [[F2:%.*]], %[[B]] ]
; CHECK-NEXT:  phi i64 [ [[G1:%.*]], %[[A]] ], [ [[G2:%.*]], %[[B]] ]
; CHECK-NEXT:  phi ptr [ [[H1:%.*]], %[[A]] ], [ [[H2:%.*]], %[[B]] ]
; CHECK-NEXT:  [[S:%.*]] = shl nsw i32 [[X]], %3
; CHECK-NEXT:  call void @use(i32 [[S]])
define void @sink(i1 %0, i32 %1, i32 %2, i32 %3, i16 %4, ptr %5, i64 %6) {
  br i1 %0, label %a, label %b
a:
  %s1 = shl nsw i32 %1, %3
  %c1 = add i32 %3, 1
  %t1 = sub i32 %1, %2
  %u1 = sub i32 %1, %3
  call void @use(i32 %u1)
  %f1 = add nsw i32 %1, %3
  %g1 = zext i32 %1 to i64
  %h1 = getelementptr i32, ptr %5, i64 %6
  br label %c
b:
  %s2 = shl nsw i32 %2, %3
  %c2 = add i32 %3, 2
  %t2 = sub i32 %2, %1
  %u2 = sub i32 %2, %3
  %f2 = add i32 %2, %3
  %g2 = zext i16 %4 to i64
  %h2 = getelementptr i64, ptr %5, i64 %6
  br label %c
c:
  %s = phi i32 [ %s1, %a ], [ %s2, %b ]
  %p = phi i32 [ %c1, %a ], [ %c2, %b ]
  %t = phi i32 [ %t1, %a ], [ %t2, %b ]
  %u = phi i32 [ %u1, %a ], [ %u2, %b ]
  %f = phi i32 [ %f1, %a ], [ %f2, %b ]
  %g = phi i64 [ %g1, %a ], [ %g2, %b ]
  %h = phi ptr [ %h1, %a ], [ %h2, %b ]
  call void @use(i32 %s)
  call void @use(i32 %p)
  call void @use(i32 %t)
  call void @use(i32 %u)
  call void @use(i32 %f)
  %gep = getelementptr i8, ptr %h, i64 %g
  call void @usep(ptr %gep)
  ret void
}

; Nothing comes before a landing pad.
; CHECK-LABEL: @sink_landingpad
; CHECK:       phi i32
; CHECK-NEXT:  landingpad
define void @sink_landingpad(i32 %0, i32 %1, i32 %2) personality ptr null {
  %a = add i32 %0, %2
  invoke void @use(i32 1) to label %n unwind label %u
n:
  %b = add i32 %1, %2
  invoke void @use(i32 2) to label %r unwind label %u
u:
  %p = phi i32 [ %a, %3 ], [ %b, %n ]
  %l = landingpad { ptr, i32 } cleanup
  call void @use(i32 %p)
  resume { ptr, i32 } %l
r:
  ret void
}

; Offsets from the same pointer or symbol; less than says nothing without a flag.
; CHECK-LABEL: @compare_offsets
; CHECK-NEXT:  [[A:%.*]] = getelementptr i8, ptr %0, i64 8
; CHECK-NEXT:  [[B:%.*]] = getelementptr i8, ptr %0, i64 4
; CHECK-NEXT:  [[L:%.*]] = icmp ult ptr [[B]], [[A]]
; CHECK-NEXT:  [[C:%.*]] = getelementptr i8, ptr %1, i64 8
; CHECK-NEXT:  [[E:%.*]] = icmp eq ptr [[A]], [[C]]
; CHECK-NEXT:  call void @tests(i1 true, i1 false, i1 true, i1 false, i1 true, i1 [[L]], i1 [[E]])
@two = external global [2 x i32]
define void @compare_offsets(ptr %0, ptr %1) {
  %a = getelementptr i8, ptr %0, i64 8
  %a2 = getelementptr i32, ptr %0, i64 2
  %b = getelementptr i8, ptr %0, i64 4
  %t = icmp eq ptr %a, %a2
  %u = icmp eq ptr %a, %b
  %v = icmp ne ptr %b, %0
  %w = icmp ne ptr getelementptr (i8, ptr @two, i64 4), getelementptr (i32, ptr @two, i64 1)
  %x = icmp ne ptr getelementptr (i8, ptr @two, i64 8), @two
  %l = icmp ult ptr %b, %a
  %c = getelementptr i8, ptr %1, i64 8
  %e = icmp eq ptr %a, %c
  call void @tests(i1 %t, i1 %u, i1 %v, i1 %w, i1 %x, i1 %l, i1 %e)
  ret void
}
declare void @tests(i1, i1, i1, i1, i1, i1, i1)

; X > Y - 1 is X >= Y if Y - 1 does not wrap.
; CHECK-LABEL: @compare_next
; CHECK:       icmp sge i32 %0, %1
; CHECK-NEXT:  icmp slt i32 %0, %1
; CHECK-NEXT:  icmp sgt i32 %0, %1
; CHECK-NEXT:  icmp ule i32 %0, %1
; CHECK-NEXT:  icmp sgt i32 %1, %0
; CHECK-NEXT:  icmp sgt i32 %0, %{{[2-9]}}
; CHECK-NEXT:  icmp sge i32 %0, %{{[2-9]}}
; CHECK-NEXT:  icmp slt i32 %0, %{{[2-9]}}
; CHECK-NEXT:  icmp eq i32 %0, %{{[2-9]}}
; CHECK-NEXT:  icmp ugt i32 %0, %{{[2-9]}}
; CHECK-NEXT:  icmp slt i1 %2, %{{[4-9]|10}}
; CHECK:       [[Z:%.*]] = shl nsw i32 %1, 1
; CHECK-NEXT:  icmp sge i32 %0, [[Z]]
define void @compare_next(i32 %0, i32 %1, i1 %2, i1 %3) {
  %d = add nsw i32 %1, -1
  %u = add nsw i32 %1, 1
  %v = add nuw i32 %1, 1
  %w = add nuw i32 %1, -1
  %x = add i32 %1, -1
  %y = add i1 %3, true
  %y2 = add nsw i1 %3, true
  %a = icmp sgt i32 %0, %d
  %b = icmp sle i32 %0, %d
  %c = icmp sge i32 %0, %u
  %e = icmp ult i32 %0, %v
  %f = icmp sle i32 %1, %d
  %f2 = icmp sge i32 %d, %0
  %g = icmp sgt i32 %0, %x
  %h = icmp sge i32 %0, %d
  %i = icmp slt i32 %0, %v
  %j = icmp eq i32 %0, %u
  %k = icmp ugt i32 %0, %w
  %l = icmp slt i1 %2, %y2
  %z = shl nsw i32 %1, 1
  %m = icmp sge i32 %0, %z
  call void @tests(i1 %a, i1 %b, i1 %c, i1 %e, i1 %f2, i1 %g, i1 %h)
  call void @tests(i1 %i, i1 %j, i1 %k, i1 %l, i1 %m, i1 0, i1 0)
  ret void
}

; Only the constant data that the program cannot replace, up to its end.
; CHECK-LABEL: @strlen_of_constant
; CHECK-NEXT:  [[C:%.*]] = call i64 @strlen(ptr @no_nul)
; CHECK-NEXT:  [[D:%.*]] = call i64 @strlen(ptr @variable)
; CHECK-NEXT:  [[E:%.*]] = call i64 @strlen(ptr @replaceable)
; CHECK-NEXT:  [[F:%.*]] = call i64 @strlen(ptr getelementptr (i8, ptr @string, i64 6))
; CHECK-NEXT:  [[G:%.*]] = call i64 @strlen(ptr @string) #
; CHECK-NEXT:  call void @lengths(i64 3, i64 1, i64 [[C]], i64 [[D]], i64 [[E]], i64 [[F]], i64 [[G]])
@string = constant [6 x i8] c"abc\00d\00"
@no_nul = constant [2 x i8] c"ab"
@variable = global [2 x i8] c"a\00"
@replaceable = weak constant [2 x i8] c"a\00"
define void @strlen_of_constant() {
  %a = call i64 @strlen(ptr @string)
  %b = call i64 @strlen(ptr getelementptr (i8, ptr @string, i64 4))
  %c = call i64 @strlen(ptr @no_nul)
  %d = call i64 @strlen(ptr @variable)
  %e = call i64 @strlen(ptr @replaceable)
  %f = call i64 @strlen(ptr getelementptr (i8, ptr @string, i64 6))
  %g = call i64 @strlen(ptr @string) nobuiltin
  call void @lengths(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f, i64 %g)
  ret void
}
declare i64 @strlen(ptr)
declare void @lengths(i64, i64, i64, i64, i64, i64, i64)

; CHECK-LABEL: @comparisons_of_constants
; CHECK-NEXT:  [[A:%.*]] = call i32 @strcmp(ptr @no_nul, ptr @no_nul_too)
; CHECK-NEXT:  [[B:%.*]] = call i32 @strncmp(ptr %0, ptr @string, i64 3)
; CHECK-NEXT:  [[C:%.*]] = call i32 @memcmp(ptr @no_nul, ptr @no_nul_too, i64 3)
; CHECK-NEXT:  call void @values(i32 -1, i32 1, i32 0, i32 [[A]])
; CHECK-NEXT:  call void @values(i32 0, i32 1, i32 0, i32 [[B]])
; CHECK-NEXT:  call void @values(i32 -1, i32 0, i32 0, i32 [[C]])
@high = constant [2 x i8] c"\FF\00"
@no_nul_too = constant [2 x i8] c"ab"
@same_until_nul = constant [6 x i8] c"abc\00e\00"
@empty = constant [1 x i8] zeroinitializer
define void @comparisons_of_constants(ptr %0) {
  %a = call i32 @strcmp(ptr @string, ptr @high)
  %b = call i32 @strcmp(ptr @string, ptr @empty)
  %c = call i32 @strcmp(ptr @string, ptr @same_until_nul)
  %d = call i32 @strcmp(ptr @no_nul, ptr @no_nul_too)
  %e = call i32 @strncmp(ptr @string, ptr @no_nul, i64 2)
  %f = call i32 @strncmp(ptr @string, ptr getelementptr (i8, ptr @string, i64 6), i64 0)
  %g = call i32 @strncmp(ptr @high, ptr @string, i64 1)
  %h = call i32 @strncmp(ptr %0, ptr @string, i64 3)
  %i = call i32 @memcmp(ptr @string, ptr @same_until_nul, i64 6)
  %j = call i32 @memcmp(ptr @string, ptr @same_until_nul, i64 4)
  %k = call i32 @memcmp(ptr %0, ptr %0, i64 6)
  %l = call i32 @memcmp(ptr @no_nul, ptr @no_nul_too, i64 3)
  call void @values(i32 %a, i32 %b, i32 %c, i32 %d)
  call void @values(i32 %e, i32 %g, i32 %f, i32 %h)
  call void @values(i32 %i, i32 %j, i32 %k, i32 %l)
  ret void
}
declare i32 @strcmp(ptr, ptr) memory(read)
declare i32 @strncmp(ptr, ptr, i64) memory(read)
declare i32 @memcmp(ptr, ptr, i64) memory(read)
declare void @values(i32, i32, i32, i32)

; CHECK-LABEL: @compare_empty
; CHECK-NEXT:  [[A:%.*]] = load i8, ptr %0, align 1
; CHECK-NEXT:  [[B:%.*]] = zext i8 [[A]] to i32
; CHECK-NEXT:  [[C:%.*]] = load i8, ptr %0, align 1
; CHECK-NEXT:  [[D:%.*]] = zext i8 [[C]] to i32
; CHECK-NEXT:  [[E:%.*]] = sub nsw i32 0, [[D]]
; CHECK-NEXT:  call void @values(i32 [[B]], i32 [[E]], i32 0, i32 0)
define void @compare_empty(ptr %0) {
  %a = call i32 @strcmp(ptr %0, ptr @empty)
  %b = call i32 @strcmp(ptr getelementptr (i8, ptr @string, i64 5), ptr %0)
  call void @values(i32 %a, i32 %b, i32 0, i32 0)
  ret void
}

; The program may define these functions.
; CHECK-LABEL: @no_builtins
; CHECK-NEXT:  call i64 @strlen(ptr @string)
; CHECK-NEXT:  call double @pow(double %0, double 1.000000e+00)
define i64 @no_builtins(double %0) "no-builtins" {
  %a = call i64 @strlen(ptr @string)
  %b = call double @pow(double %0, double 1.0)
  call void @usef(double %b)
  ret i64 %a
}

; %e reaches over the end, and %h is behind it; %g has no constant in bytes.
; CHECK-LABEL: @load_of_constant
; CHECK-NEXT:  [[E:%.*]] = load i32, ptr getelementptr (i8, ptr @ints, i64 5)
; CHECK-NEXT:  [[F:%.*]] = load volatile i32, ptr @ints
; CHECK-NEXT:  [[G:%.*]] = load ptr, ptr @ints
; CHECK-NEXT:  [[H:%.*]] = load i8, ptr getelementptr (i8, ptr @ints, i64 9)
; CHECK-NEXT:  call void @loads(i32 1, i32 -2, i16 -512, double 2.500000e+00, i32 [[E]], i32 [[F]], ptr [[G]], i8 [[H]])
@ints = constant [2 x i32] [i32 1, i32 -2]
@doubles = constant [2 x double] [double 1.0, double 2.5]
define void @load_of_constant() {
  %a = load i32, ptr @ints
  %b = load i32, ptr getelementptr (i8, ptr @ints, i64 4)
  %c = load i16, ptr getelementptr (i8, ptr @ints, i64 3)
  %d = load double, ptr getelementptr (i8, ptr @doubles, i64 8)
  %e = load i32, ptr getelementptr (i8, ptr @ints, i64 5)
  %f = load volatile i32, ptr @ints
  %g = load ptr, ptr @ints
  %h = load i8, ptr getelementptr (i8, ptr @ints, i64 9)
  call void @loads(i32 %a, i32 %b, i16 %c, double %d, i32 %e, i32 %f, ptr %g, i8 %h)
  ret void
}
declare void @loads(i32, i32, i16, double, i32, i32, ptr, i8)

declare i32 @no_effect(i32) nounwind willreturn memory(none)
declare i32 @effect(i32)

; Neither callee has the type of its call, yet each has its own attributes.
; CHECK-LABEL: @wrong_type
; CHECK-NEXT:    call void @effect()
; CHECK-NEXT:    ret void
define void @wrong_type() {
  call void @no_effect()
  call void @effect()
  ret void
}

; The other operand may be poison where it is not selected.
; CHECK-LABEL: @select_or_null
; CHECK-NEXT:  [[A:%.*]] = icmp ne ptr %2, null
; CHECK-NEXT:  [[B:%.*]] = select i1 %0, i1 [[A]], i1 false
; CHECK-NEXT:  [[C:%.*]] = icmp eq ptr %2, null
; CHECK-NEXT:  [[D:%.*]] = select i1 %0, i1 true, i1 [[C]]
; CHECK-NEXT:  [[E:%.*]] = icmp eq ptr %2, null
; CHECK-NEXT:  [[F:%.*]] = select i1 %0, i1 [[E]], i1 true
; CHECK-NEXT:  [[G:%.*]] = select i1 %1, i1 [[F]], i1 true
; CHECK-NEXT:  [[H:%.*]] = select i1 %0, ptr %2, ptr @g
; CHECK-NEXT:  [[I:%.*]] = icmp eq ptr [[H]], null
; CHECK-NEXT:  call void @tests(i1 [[B]], i1 [[D]], i1 [[G]], i1 [[I]], i1 %0, i1 false, i1 false)
define void @select_or_null(i1 %0, i1 %1, ptr %2) {
  %a = select i1 %0, ptr %2, ptr null
  %b = icmp ne ptr %a, null
  %c = select i1 %0, ptr null, ptr %2
  %d = icmp eq ptr %c, null
  %e = select i1 %1, ptr %a, ptr null
  %f = icmp eq ptr %e, null
  %h = select i1 %0, ptr %2, ptr @g
  %i = icmp eq ptr %h, null
  %j = select i1 %0, ptr @g, ptr null
  %k = icmp ne ptr %j, null
  call void @tests(i1 %b, i1 %d, i1 %f, i1 %i, i1 %k, i1 false, i1 false)
  ret void
}

; Two tests of one value are one if a range of values passes both, or either.
; CHECK-LABEL: @range_tests
; CHECK-NEXT:  [[A:%.*]] = add i32 %0, -470
; CHECK-NEXT:  [[B:%.*]] = icmp ult i32 [[A]], 6
; CHECK-NEXT:  [[C:%.*]] = add i32 %0, -5
; CHECK-NEXT:  [[D:%.*]] = icmp ult i32 [[C]], -9
; CHECK-NEXT:  [[E:%.*]] = icmp eq i32 %0, 5
; CHECK-NEXT:  [[F:%.*]] = icmp ne i32 %0, 5
; CHECK-NEXT:  [[G:%.*]] = icmp ugt i32 %0, 6
; CHECK-NEXT:  [[H:%.*]] = icmp slt i32 %0, -3
; CHECK-NEXT:  [[I:%.*]] = icmp ult i32 %0, 3
; CHECK-NEXT:  [[J:%.*]] = icmp sgt i32 %0, 7
; CHECK-NEXT:  call void @ranges(i1 [[B]], i1 [[D]], i1 [[E]], i1 [[F]], i1 [[G]], i1 [[H]], i1 [[I]], i1 [[J]], i1 true, i1 false)
define void @range_tests(i32 %0) {
  %a1 = icmp sgt i32 %0, 469
  %a2 = icmp slt i32 %0, 476
  %a = select i1 %a1, i1 %a2, i1 false
  %b1 = icmp slt i32 %0, -4
  %b2 = icmp sgt i32 %0, 4
  %b3 = or i1 %b1, %b2
  %c1 = icmp ugt i32 %0, 4
  %c2 = icmp ult i32 %0, 6
  %c = and i1 %c1, %c2
  %d1 = icmp ult i32 %0, 5
  %d2 = icmp ugt i32 %0, 5
  %d = select i1 %d1, i1 true, i1 %d2
  %e1 = icmp eq i32 %0, 7
  %e2 = icmp ugt i32 %0, 7
  %e = or i1 %e1, %e2
  %f1 = icmp slt i32 %0, 9
  %f2 = icmp slt i32 %0, -3
  %f = and i1 %f1, %f2
  %g1 = add i32 %0, -1
  %g2 = icmp ult i32 %g1, 2
  %g3 = icmp eq i32 %0, 0
  %g = or i1 %g2, %g3
  %h1 = icmp sgt i32 %0, 7
  %h2 = icmp ne i32 %0, 3
  %h = and i1 %h1, %h2
  %i1 = icmp slt i32 %0, 9
  %i2 = icmp sgt i32 %0, 2
  %i = or i1 %i1, %i2
  %j1 = icmp slt i32 %0, 2
  %j2 = icmp sgt i32 %0, 9
  %j = and i1 %j1, %j2
  call void @ranges(i1 %a, i1 %b3, i1 %c, i1 %d, i1 %e, i1 %f, i1 %g, i1 %h, i1 %i, i1 %j)
  ret void
}
declare void @ranges(i1, i1, i1, i1, i1, i1, i1, i1, i1, i1)

; Two ranges with a gap; an add would be more if both comparisons stay; two values.
; CHECK-LABEL: @no_range
; CHECK:       or i1
; CHECK:       select i1 %{{.*}}, i1 %{{.*}}, i1 false
; CHECK:       and i1
define void @no_range(i32 %0, i32 %1) {
  %a1 = icmp eq i32 %0, 5
  %a2 = icmp eq i32 %0, 3
  %a = or i1 %a1, %a2
  %b1 = icmp sgt i32 %0, 3
  %b2 = icmp slt i32 %0, 9
  %b = select i1 %b1, i1 %b2, i1 false
  %c1 = icmp sgt i32 %1, 3
  %c = and i1 %c1, %b2
  call void @tests(i1 %a, i1 %b, i1 %c, i1 %b1, i1 %b2, i1 false, i1 false)
  ret void
}

; The other operation gives the same for the constant. Not one that gives another number, or overflows.
; CHECK-LABEL: @select_equal_result(
; CHECK-NEXT:    [[A:%.*]] = mul nsw i32 %0, 5
; CHECK-NEXT:    [[B:%.*]] = xor i32 %0, 3
; CHECK-NEXT:    call void @use2(i32 [[A]], i32 [[B]])
; CHECK-NEXT:    [[C:%.*]] = icmp eq i32 %0, 0
; CHECK-NEXT:    [[D:%.*]] = xor i32 %0, 6
; CHECK-NEXT:    [[E:%.*]] = select i1 [[C]], i32 5, i32 [[D]]
; CHECK-NEXT:    [[F:%.*]] = icmp eq i32 %0, 2147483647
; CHECK-NEXT:    [[G:%.*]] = add nsw i32 %0, 1
; CHECK-NEXT:    [[H:%.*]] = select i1 [[F]], i32 -2147483648, i32 [[G]]
; CHECK-NEXT:    call void @use2(i32 [[E]], i32 [[H]])
; CHECK-NEXT:    [[I:%.*]] = icmp eq i32 %0, 8
; CHECK-NEXT:    [[J:%.*]] = select i1 [[I]], i32 4, i32 %0
; CHECK-NEXT:    call void @use2(i32 [[J]], i32 %0)
define void @select_equal_result(i32 %0) {
  %a = icmp ne i32 %0, 0
  %b = mul nsw i32 %0, 5
  %c = select i1 %a, i32 %b, i32 %0
  %d = icmp eq i32 %0, 7
  %e = xor i32 %0, 3
  %f = select i1 %d, i32 4, i32 %e
  call void @use2(i32 %c, i32 %f)
  %g = icmp eq i32 %0, 0
  %h = xor i32 %0, 6
  %i = select i1 %g, i32 5, i32 %h
  %j = icmp eq i32 %0, 2147483647
  %k = add nsw i32 %0, 1
  %l = select i1 %j, i32 -2147483648, i32 %k
  call void @use2(i32 %i, i32 %l)
  %o = icmp eq i32 %0, 8
  %m = select i1 %o, i32 4, i32 %0
  %n = select i1 %o, i32 8, i32 %0
  call void @use2(i32 %m, i32 %n)
  ret void
}
declare void @use2(i32, i32)

; Two objects do not overlap, but the end of one can be the start of the other. Nothing is known about an empty object,
; and constants may be merged.
@weak = extern_weak global i64
@c1 = private unnamed_addr constant i64 0
@c2 = private unnamed_addr constant i64 0
; CHECK-LABEL: define void @objects(
; CHECK-NEXT:    [[A:%.*]] = alloca i64
; CHECK-NEXT:    [[B:%.*]] = alloca i64
; CHECK-NEXT:    [[EMPTY:%.*]] = alloca [0 x i8]
; CHECK-NEXT:    [[N:%.*]] = alloca i64, i64 %1
; CHECK:         [[A8:%.*]] = getelementptr i8, ptr [[A]], i64 8
; CHECK-NEXT:    store volatile i1 false, ptr %0
; CHECK-NEXT:    store volatile i1 true, ptr %0
; CHECK-NEXT:    store volatile i1 false, ptr %0
; CHECK-NEXT:    store volatile i1 false, ptr %0
; CHECK-NEXT:    [[C5:%.*]] = icmp eq ptr [[A8]], [[B]]
; CHECK-NEXT:    store volatile i1 [[C5]], ptr %0
; CHECK-NEXT:    [[C6:%.*]] = icmp eq ptr [[B]], [[A8]]
; CHECK-NEXT:    store volatile i1 [[C6]], ptr %0
; CHECK-NEXT:    [[C7:%.*]] = icmp ult ptr [[A]], [[B]]
; CHECK-NEXT:    store volatile i1 [[C7]], ptr %0
; CHECK-NEXT:    [[C8:%.*]] = icmp eq ptr [[A]], [[EMPTY]]
; CHECK-NEXT:    store volatile i1 [[C8]], ptr %0
; CHECK-NEXT:    [[C8B:%.*]] = icmp eq ptr [[EMPTY]], [[B]]
; CHECK-NEXT:    store volatile i1 [[C8B]], ptr %0
; CHECK-NEXT:    [[C9:%.*]] = icmp eq ptr [[A]], [[N]]
; CHECK-NEXT:    store volatile i1 [[C9]], ptr %0
; CHECK-NEXT:    [[C10:%.*]] = icmp eq ptr [[A]], @weak
; CHECK-NEXT:    store volatile i1 [[C10]], ptr %0
; CHECK-NEXT:    [[C11:%.*]] = icmp eq ptr [[A]], %0
; CHECK-NEXT:    store volatile i1 [[C11]], ptr %0
; CHECK-NEXT:    [[C12:%.*]] = icmp eq ptr @c1, @c2
; CHECK-NEXT:    store volatile i1 [[C12]], ptr %0
; CHECK-NEXT:    ret void
define void @objects(ptr %0, i64 %1) {
  %a = alloca i64
  %b = alloca i64
  %empty = alloca [0 x i8]
  %n = alloca i64, i64 %1
  call void @usep(ptr %a)
  call void @usep(ptr %b)
  call void @usep(ptr %empty)
  call void @usep(ptr %n)
  %a7 = getelementptr i8, ptr %a, i64 7
  %a8 = getelementptr i8, ptr %a, i64 8
  %c1 = icmp eq ptr %a, %b
  store volatile i1 %c1, ptr %0
  %c2 = icmp ne ptr %a, @g
  store volatile i1 %c2, ptr %0
  %c3 = icmp eq ptr %a7, %b
  store volatile i1 %c3, ptr %0
  %c4 = icmp eq ptr %b, %a7
  store volatile i1 %c4, ptr %0
  %c5 = icmp eq ptr %a8, %b
  store volatile i1 %c5, ptr %0
  %c6 = icmp eq ptr %b, %a8
  store volatile i1 %c6, ptr %0
  %c7 = icmp ult ptr %a, %b
  store volatile i1 %c7, ptr %0
  %c8 = icmp eq ptr %a, %empty
  store volatile i1 %c8, ptr %0
  %c8b = icmp eq ptr %empty, %b
  store volatile i1 %c8b, ptr %0
  %c9 = icmp eq ptr %a, %n
  store volatile i1 %c9, ptr %0
  %c10 = icmp eq ptr %a, @weak
  store volatile i1 %c10, ptr %0
  %c11 = icmp eq ptr %a, %0
  store volatile i1 %c11, ptr %0
  %c12 = icmp eq ptr @c1, @c2
  store volatile i1 %c12, ptr %0
  ret void
}

; A slot does not overlap what an argument points to at the entry. Two arguments may be equal.
; CHECK-LABEL: define void @references(
; CHECK:         [[A8:%.*]] = getelementptr i8, ptr [[A:%.*]], i64 8
; CHECK-NEXT:    store volatile i1 false, ptr %2
; CHECK-NEXT:    store volatile i1 true, ptr %2
; CHECK-NEXT:    [[C3:%.*]] = icmp eq ptr [[A8]], %0
; CHECK-NEXT:    store volatile i1 [[C3]], ptr %2
; CHECK-NEXT:    [[C4:%.*]] = icmp eq ptr %0, %1
; CHECK-NEXT:    store volatile i1 [[C4]], ptr %2
; CHECK-NEXT:    [[C5:%.*]] = icmp eq ptr %2, null
; CHECK-NEXT:    store volatile i1 [[C5]], ptr %2
; CHECK-NEXT:    ret void
define void @references(ptr dereferenceable(8) %0, ptr dereferenceable(8) %1, ptr %2) {
  %a = alloca i64
  call void @usep(ptr %a)
  %a8 = getelementptr i8, ptr %a, i64 8
  %c1 = icmp eq ptr %a, %0
  store volatile i1 %c1, ptr %2
  %c2 = icmp ne ptr %0, null
  store volatile i1 %c2, ptr %2
  %c3 = icmp eq ptr %a8, %0
  store volatile i1 %c3, ptr %2
  %c4 = icmp eq ptr %0, %1
  store volatile i1 %c4, ptr %2
  %c5 = icmp eq ptr %2, null
  store volatile i1 %c5, ptr %2
  ret void
}

; Null may be the address of an object in some functions, and in other address spaces.
; CHECK-LABEL: define i1 @reference_to_null(
; CHECK-NEXT:    [[C:%.*]] = icmp eq ptr %0, null
; CHECK-NEXT:    ret i1 [[C]]
define i1 @reference_to_null(ptr dereferenceable(8) %0) null_pointer_is_valid {
  %c = icmp eq ptr %0, null
  ret i1 %c
}

; CHECK-LABEL: define i1 @other_space(
; CHECK-NEXT:    [[C:%.*]] = icmp eq ptr addrspace(257) %0, null
; CHECK-NEXT:    ret i1 [[C]]
define i1 @other_space(ptr addrspace(257) dereferenceable(8) %0) {
  %c = icmp eq ptr addrspace(257) %0, null
  ret i1 %c
}

; The last two have another use of the operand, or two masks.
; CHECK-LABEL: @subtract_sum(
; CHECK-NEXT:  [[A:%.*]] = sub i32 2, %0
; CHECK-NEXT:  call void @use(i32 [[A]])
; CHECK-NEXT:  [[B:%.*]] = sub i32 0, %0
; CHECK-NEXT:  [[C:%.*]] = and i32 [[B]], 63
; CHECK-NEXT:  call void @use(i32 [[C]])
; CHECK-NEXT:  [[D:%.*]] = sub i32 -6, %0
; CHECK-NEXT:  [[E:%.*]] = and i32 [[D]], 20
; CHECK-NEXT:  call void @use(i32 [[E]])
; CHECK-NEXT:  [[F:%.*]] = add i32 %0, 7
; CHECK-NEXT:  call void @use(i32 [[F]])
; CHECK-NEXT:  [[G:%.*]] = sub i32 9, [[F]]
; CHECK-NEXT:  call void @use(i32 [[G]])
; CHECK-NEXT:  [[H:%.*]] = and i32 [[F]], 15
; CHECK-NEXT:  [[I:%.*]] = sub i32 31, [[H]]
; CHECK-NEXT:  call void @use(i32 [[I]])
; CHECK-NEXT:  ret void
define void @subtract_sum(i32 %0) {
  %a1 = add nsw i32 %0, 3
  %a = sub nsw i32 5, %a1
  call void @use(i32 %a)
  %b1 = add i32 %0, -1
  %b2 = and i32 %b1, 63
  %b3 = add nuw nsw i32 %b2, 1
  %b = sub nuw nsw i32 64, %b3
  call void @use(i32 %b)
  %c1 = add i32 %0, 5
  %c2 = and i32 %c1, 20
  %c = sub i32 20, %c2
  call void @use(i32 %c)
  %d1 = add i32 %0, 7
  call void @use(i32 %d1)
  %d = sub i32 9, %d1
  call void @use(i32 %d)
  %e1 = and i32 %d1, 15
  %e = sub i32 31, %e1
  call void @use(i32 %e)
  ret void
}

; std::max of two numbers in memory: they were loaded before, without the tag of
; the last load.
; CHECK-LABEL: @load_of_select(
; CHECK-NEXT:  [[V:%.*]] = load i32, ptr %0, align 4
; CHECK-NEXT:  store i64 0, ptr %1, align 2
; CHECK-NEXT:  [[C:%.*]] = icmp slt i32 [[V]], %2
; CHECK-NEXT:  [[X:%.*]] = load i32, ptr %1, align 2{{$}}
; CHECK-NEXT:  [[Y:%.*]] = load i32, ptr %0, align 4{{$}}
; CHECK-NEXT:  [[Z:%.*]] = select i1 [[C]], i32 [[X]], i32 [[Y]]
; CHECK-NEXT:  ret i32 [[Z]]
define i32 @load_of_select(ptr %0, ptr %1, i32 %2) {
  %v = load i32, ptr %0, align 4
  store i64 0, ptr %1, align 2
  %c = icmp slt i32 %v, %2
  %p = select i1 %c, ptr %1, ptr %0
  %w = load i32, ptr %p, align 16, !range !{i32 0, i32 9}
  ret i32 %w
}

; CHECK-LABEL: @load_of_argument(
; CHECK-NEXT:  [[X:%.*]] = load i32, ptr @g, align 4
; CHECK-NEXT:  [[Y:%.*]] = load i32, ptr %1, align 1
; CHECK-NEXT:  select i1 %0, i32 [[X]], i32 [[Y]]
define i32 @load_of_argument(i1 %0, ptr dereferenceable(4) %1) {
  %p = select i1 %0, ptr @g, ptr %1
  %v = load i32, ptr %p
  ret i32 %v
}

; Only a part of the memory was read before, or it may be free since then; one load
; is volatile; one select has a store.
; CHECK-LABEL: @load_of_select_stays(
; CHECK:       [[P:%.*]] = select i1 %3, ptr %0, ptr @g
; CHECK-NEXT:  load i64, ptr [[P]]
; CHECK:       [[P:%.*]] = select i1 %3, ptr @g, ptr %1
; CHECK-NEXT:  load i32, ptr [[P]]
; CHECK:       [[P:%.*]] = select i1 %3, ptr @g, ptr getelementptr
; CHECK-NEXT:  load volatile i32, ptr [[P]]
; CHECK:       [[P:%.*]] = select i1 %3, ptr @g, ptr getelementptr
; CHECK-NEXT:  store i32 1, ptr [[P]]
; CHECK-NEXT:  load i32, ptr [[P]]
define void @load_of_select_stays(ptr %0, ptr dereferenceable(4) %1, ptr %2, i1 %3) {
  %a = load i32, ptr %0
  call void @use(i32 %a)
  %b = load i32, ptr %0
  %p = select i1 %3, ptr %0, ptr @g
  %v = load i64, ptr %p
  store volatile i64 %v, ptr %2
  %c = load volatile i32, ptr %1
  call void @use(i32 %b)
  %q = select i1 %3, ptr @g, ptr %1
  %w = load i32, ptr %q
  store volatile i32 %w, ptr %2
  %r = select i1 %3, ptr @g, ptr getelementptr (i8, ptr @g, i64 4)
  %x = load volatile i32, ptr %r
  %s = select i1 %3, ptr @g, ptr getelementptr (i8, ptr @g, i64 8)
  store i32 1, ptr %s
  %y = load i32, ptr %s
  store volatile i32 %y, ptr %2
  ret void
}

; An i48 has a size of 8, but the first load reads only 6 bytes, so an i64 cannot be speculated.
; CHECK-LABEL: @load_of_select_wide(
; CHECK:       [[P:%.*]] = select i1 %1, ptr %0, ptr @g
; CHECK-NEXT:  load i64, ptr [[P]]
define i64 @load_of_select_wide(ptr %0, i1 %1) {
  %a = load volatile i48, ptr %0
  %p = select i1 %1, ptr %0, ptr @g
  %v = load i64, ptr %p
  ret i64 %v
}

; Each select would need twice as many loads as the one before.
; CHECK-LABEL: @load_of_many_selects(
; CHECK-NOT:   select i1 {{.*}}, i32
; CHECK:       [[V:%.*]] = load i32, ptr %
; CHECK-NEXT:  ret i32 [[V]]
define i32 @load_of_many_selects(i1 %0, i1 %1, i1 %2) {
  %s1 = select i1 %0, ptr @g, ptr getelementptr (i8, ptr @g, i64 4)
  %s2 = select i1 %1, ptr @g, ptr getelementptr (i8, ptr @g, i64 8)
  %s3 = select i1 %0, ptr %s2, ptr %s1
  %s4 = select i1 %1, ptr %s3, ptr %s2
  %s5 = select i1 %2, ptr %s4, ptr %s3
  %s6 = select i1 %0, ptr %s5, ptr %s4
  %s7 = select i1 %1, ptr %s6, ptr %s5
  %s8 = select i1 %2, ptr %s7, ptr %s6
  %s9 = select i1 %0, ptr %s8, ptr %s7
  %v = load i32, ptr %s9
  ret i32 %v
}

; X & (X | Y) and X | (X & Y) are X, also with other orders; a third value or a
; different op in between is not.
; CHECK-LABEL: @absorb(
; CHECK-NEXT:  [[E:%.*]] = or i32 %1, %2
; CHECK-NEXT:  [[F:%.*]] = and i32 %0, [[E]]
; CHECK-NEXT:  [[G:%.*]] = xor i32 %0, %1
; CHECK-NEXT:  [[H:%.*]] = or i32 %0, [[G]]
; CHECK-NEXT:  call void @use(i32 %0)
; CHECK-NEXT:  call void @use(i32 %0)
; CHECK-NEXT:  call void @use(i32 %0)
; CHECK-NEXT:  call void @use(i32 %0)
; CHECK-NEXT:  call void @use(i32 [[F]])
; CHECK-NEXT:  call void @use(i32 [[H]])
; CHECK-NEXT:  ret void
define void @absorb(i32 %0, i32 %1, i32 %2) {
  %a1 = or i32 %0, %1
  %a = and i32 %0, %a1
  %b1 = or i32 %1, %0
  %b = and i32 %b1, %0
  %c1 = and i32 %0, %1
  %c = or i32 %c1, %0
  %d1 = and i32 %1, %0
  %d = or i32 %0, %d1
  %e = or i32 %1, %2
  %f = and i32 %0, %e
  %g = xor i32 %0, %1
  %h = or i32 %0, %g
  call void @use(i32 %a)
  call void @use(i32 %b)
  call void @use(i32 %c)
  call void @use(i32 %d)
  call void @use(i32 %f)
  call void @use(i32 %h)
  ret void
}

; A store of `freeze poison` can go if nothing else writes the bytes of the slot: %x + 8 and %z + 4. What other functions or
; stores write may be poison.
; CHECK-LABEL: @store_uninitialized
; CHECK-NEXT:    [[X:%.*]] = alloca { ptr, i32 }
; CHECK-NEXT:    [[Y:%.*]] = alloca i32
; CHECK-NEXT:    [[Z:%.*]] = alloca [2 x i32]
; CHECK-NEXT:    store ptr %0, ptr [[X]], align 8
; CHECK-NEXT:    call void @use_byval(ptr byval({ ptr, i32 }) [[X]])
; CHECK-NEXT:    store i32 0, ptr [[Y]], align 4
; CHECK-NEXT:    call void @use_pointer(ptr captures(none) [[Y]])
; CHECK-NEXT:    store i32 0, ptr [[Z]], align 4
; CHECK-NEXT:    store i32 %1, ptr [[Z]], align 4
; CHECK-NEXT:    store i32 0, ptr %0, align 4
; CHECK-NEXT:    call void @read_pointer(ptr readonly captures(none) [[Z]])
; CHECK-NEXT:    ret void
define void @store_uninitialized(ptr %0, i32 %1) {
  %u = freeze i32 poison
  %x = alloca { ptr, i32 }
  %y = alloca i32
  %z = alloca [2 x i32]
  store ptr %0, ptr %x
  %x8 = getelementptr i8, ptr %x, i64 8
  store i32 %u, ptr %x8
  call void @use_byval(ptr byval({ ptr, i32 }) %x)
  store i32 %u, ptr %y
  call void @use_pointer(ptr captures(none) %y)
  store i32 %u, ptr %z
  store i32 %1, ptr %z
  %z4 = getelementptr i8, ptr %z, i64 4
  store i32 %u, ptr %z4
  store i32 %u, ptr %0
  call void @read_pointer(ptr readonly captures(none) %z)
  ret void
}
declare void @use_byval(ptr)

; CHECK-LABEL: @store_uninitialized_filled
; CHECK-NEXT:    [[X:%.*]] = alloca i64
; CHECK-NEXT:    call void @llvm.memset.p0.i64(ptr [[X]], i8 %0, i64 5, i1 false)
; CHECK-NEXT:    [[P:%.*]] = getelementptr i8, ptr [[X]], i64 4
; CHECK-NEXT:    store i32 0, ptr [[P]], align 4
; CHECK-NEXT:    call void @read_pointer(ptr readonly captures(none) [[X]])
; CHECK-NEXT:    ret void
define void @store_uninitialized_filled(i8 %0) {
  %u = freeze i32 poison
  %x = alloca i64
  call void @llvm.memset.p0.i64(ptr %x, i8 %0, i64 5, i1 false)
  %p = getelementptr i8, ptr %x, i64 4
  store i32 %u, ptr %p
  call void @read_pointer(ptr readonly captures(none) %x)
  ret void
}
declare void @use_pointer(ptr)
declare void @read_pointer(ptr)

; freeze poison => 0; storing it is not storing poison
; freeze x => x, if x is computed from frozen values without poison-generating flags or shifts by unknown amounts
; CHECK-LABEL: @freezes
; CHECK-NEXT:    [[X:%.*]] = freeze i8 %0
; CHECK-NEXT:    [[Y:%.*]] = zext i8 [[X]] to i32
; CHECK-NEXT:    [[Z:%.*]] = shl i32 [[Y]], 8
; CHECK-NEXT:    [[V:%.*]] = or i32 [[Z]], 1
; CHECK-NEXT:    call void @use(i32 [[V]])
; CHECK-NEXT:    [[A:%.*]] = shl i32 [[Y]], %1
; CHECK-NEXT:    [[B:%.*]] = freeze i32 [[A]]
; CHECK-NEXT:    call void @use(i32 [[B]])
; CHECK-NEXT:    [[C:%.*]] = add nsw i32 [[Y]], -7
; CHECK-NEXT:    [[D:%.*]] = freeze i32 [[C]]
; CHECK-NEXT:    call void @use(i32 [[D]])
; CHECK-NEXT:    [[E:%.*]] = zext nneg i8 [[X]] to i32
; CHECK-NEXT:    [[F:%.*]] = freeze i32 [[E]]
; CHECK-NEXT:    call void @use(i32 [[F]])
; CHECK-NEXT:    store volatile float 0.000000e+00, ptr @g
; CHECK-NEXT:    store volatile ptr null, ptr @g
; CHECK-NEXT:    store <2 x i32> zeroinitializer, ptr @g
define void @freezes(i8 %0, i32 %1) {
  %u = freeze i32 poison
  %a = and i32 %u, -256
  %b = or i32 %a, 1
  %c = freeze i32 %b
  %d = and i32 %c, -65281
  %e = freeze i8 %0
  %f = zext i8 %e to i32
  %g = shl i32 %f, 8
  %h = or i32 %d, %g
  %i = freeze i32 %h
  call void @use(i32 %i)
  %j = shl i32 %f, %1
  %k = freeze i32 %j
  call void @use(i32 %k)
  %l = add nsw i32 %f, -7
  %m = freeze i32 %l
  call void @use(i32 %m)
  %n = zext nneg i8 %e to i32
  %o = freeze i32 %n
  call void @use(i32 %o)
  %p = freeze float poison
  store volatile float %p, ptr @g
  %q = freeze ptr poison
  store volatile ptr %q, ptr @g
  %r = freeze <2 x i32> poison
  store <2 x i32> %r, ptr @g
  ret void
}

; CHECK-LABEL: @bools
; CHECK-NEXT:  %4 = icmp eq i8 %0, %1
; CHECK-NEXT:  store i8 %0, ptr @g
; CHECK-NEXT:  %5 = trunc nuw i32 %2 to i8
; CHECK-NEXT:  store i8 %5, ptr @g
define i1 @bools(i8 %0, i8 %1, i32 %2) {
  %a = trunc nuw i8 %0 to i1
  %b = trunc nuw i8 %1 to i1
  %c = trunc nuw i32 %2 to i1
  %d = zext i1 %a to i32
  %e = zext i1 %b to i32
  %f = icmp eq i32 %d, %e
  %g = zext i1 %a to i8
  store i8 %g, ptr @g
  %h = zext i1 %c to i8
  store i8 %h, ptr @g
  ret i1 %f
}

; The flags of the GEP go to the product. A difference in i32, and one of two other pointers, stay.
; CHECK-LABEL: @pointer_difference
; CHECK-NEXT:  %4 = shl nuw nsw i64 %1, 3
; CHECK-NEXT:  call void @use64(i64 %4)
; CHECK-NEXT:  call void @use64(i64 %1)
; CHECK-NEXT:  %5 = sdiv i64 %4, 4
; CHECK-NEXT:  call void @use64(i64 %5)
; CHECK-NEXT:  %6 = mul i64 %1, 12
; CHECK-NEXT:  call void @use64(i64 %6)
; CHECK-NEXT:  %7 = sdiv exact i64 %6, 12
; CHECK-NEXT:  call void @use64(i64 %7)
; CHECK-NEXT:  %8 = mul nsw i64 %1, 12
; CHECK-NEXT:  call void @use64(i64 %8)
; CHECK-NEXT:  call void @use64(i64 %1)
; CHECK-NEXT:  %9 = sdiv i64 %8, 6
; CHECK-NEXT:  call void @use64(i64 %9)
; CHECK-NEXT:  %10 = ptrtoint ptr %0 to i32
; CHECK-NEXT:  %11 = getelementptr inbounds nuw [8 x i8], ptr %0, i64 %1
; CHECK-NEXT:  %12 = ptrtoint ptr %11 to i32
; CHECK-NEXT:  %13 = sub i32 %12, %10
; CHECK-NEXT:  call void @use(i32 %13)
; CHECK-NEXT:  %14 = getelementptr inbounds [8 x i8], ptr %0, i64 %1
; CHECK-NEXT:  %15 = ptrtoaddr ptr %14 to i64
; CHECK-NEXT:  %16 = ptrtoaddr ptr %2 to i64
; CHECK-NEXT:  %17 = sub i64 %15, %16
; CHECK-NEXT:  call void @use64(i64 %17)
; CHECK-NEXT:  ret void
define void @pointer_difference(ptr %0, i64 %1, ptr %2) {
  %base = ptrtoaddr ptr %0 to i64
  %a = getelementptr inbounds nuw i64, ptr %0, i64 %1
  %a1 = ptrtoaddr ptr %a to i64
  %a2 = sub i64 %a1, %base
  call void @use64(i64 %a2)
  %a3 = sdiv exact i64 %a2, 8
  call void @use64(i64 %a3)
  %a4 = sdiv i64 %a2, 4
  call void @use64(i64 %a4)
  %b = getelementptr [3 x i32], ptr %0, i64 %1
  %b1 = ptrtoint ptr %b to i64
  %b2 = sub i64 %b1, %base
  call void @use64(i64 %b2)
  %b3 = sdiv exact i64 %b2, 12
  call void @use64(i64 %b3)
  %c = getelementptr inbounds [3 x i32], ptr %0, i64 %1
  %c1 = ptrtoint ptr %c to i64
  %c2 = sub i64 %c1, %base
  call void @use64(i64 %c2)
  %c3 = sdiv i64 %c2, 12
  call void @use64(i64 %c3)
  %c4 = sdiv i64 %c2, 6
  call void @use64(i64 %c4)
  %d = ptrtoint ptr %0 to i32
  %d1 = getelementptr inbounds nuw i64, ptr %0, i64 %1
  %d2 = ptrtoint ptr %d1 to i32
  %d3 = sub i32 %d2, %d
  call void @use(i32 %d3)
  %e = getelementptr inbounds i64, ptr %0, i64 %1
  %e1 = ptrtoaddr ptr %e to i64
  %e2 = ptrtoaddr ptr %2 to i64
  %e3 = sub i64 %e1, %e2
  call void @use64(i64 %e3)
  ret void
}
declare void @use64(i64)

; CHECK-LABEL: @is_constant
; CHECK-NEXT:  %2 = call i1 @llvm.is.constant.i32(i32 %0)
; CHECK-NEXT:  %3 = call i1 @llvm.is.constant.p0(ptr @g)
; CHECK-NEXT:  call void @use1(i1 true)
; CHECK-NEXT:  call void @use1(i1 true)
; CHECK-NEXT:  call void @use1(i1 %2)
; CHECK-NEXT:  call void @use1(i1 true)
; CHECK-NEXT:  call void @use1(i1 %3)
define void @is_constant(i32 %0) {
  %a = call i1 @llvm.is.constant.i32(i32 5)
  %b = call i1 @llvm.is.constant.f64(double 1.0)
  %c = call i1 @llvm.is.constant.i32(i32 %0)
  %d = call i1 @llvm.is.constant.p0(ptr null)
  %e = call i1 @llvm.is.constant.p0(ptr @g)
  call void @use1(i1 %a)
  call void @use1(i1 %b)
  call void @use1(i1 %c)
  call void @use1(i1 %d)
  call void @use1(i1 %e)
  ret void
}
declare i1 @llvm.is.constant.i32(i32)
declare i1 @llvm.is.constant.f64(double)
declare i1 @llvm.is.constant.p0(ptr)

; The second comparison follows from the first, or excludes it. NaN is neither.
; CHECK-LABEL: @two_comparisons(
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    [[L:%.*]] = icmp ult i32 %0, %1
; CHECK-NEXT:    call void @use1(i1 [[L]])
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    [[H:%.*]] = fcmp olt float %2, %3
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    [[G:%.*]] = fcmp oge float %2, %3
; CHECK-NEXT:    [[O:%.*]] = select i1 [[G]], i1 true, i1 [[H]]
; CHECK-NEXT:    call void @use1(i1 [[O]])
; CHECK-NEXT:    ret void
define void @two_comparisons(i32 %0, i32 %1, float %2, float %3) {
  %a = icmp slt i32 %0, %1
  %b = icmp slt i32 %1, %0
  %c = select i1 %a, i1 %b, i1 false
  call void @use1(i1 %c)
  %d = icmp ult i32 %0, %1
  %e = icmp uge i32 %1, %0
  %f = and i1 %e, %d
  call void @use1(i1 %f)
  %g = icmp ne i32 %0, %1
  %h = icmp uge i32 %1, %0
  %i = select i1 %g, i1 true, i1 %h
  call void @use1(i1 %i)
  %j = fcmp olt float %2, %3
  %k = fcmp uno float %3, %2
  %l = select i1 %j, i1 %k, i1 false
  call void @use1(i1 %l)
  %m = fcmp oge float %2, %3
  %n = select i1 %m, i1 true, i1 %j
  call void @use1(i1 %n)
  ret void
}

; CHECK-LABEL: @below_maximum(
; CHECK-NEXT:    [[C:%.*]] = icmp ne i32 %0, 0
; CHECK-NEXT:    ret i1 [[C]]
define i1 @below_maximum(i32 %0) {
  %x = add i32 %0, -1
  %c = icmp ult i32 %x, -1
  ret i1 %c
}

; CHECK-LABEL: @shifted_ones(
; CHECK-NEXT:    ret i32 -1
define i32 @shifted_ones(i32 %0) {
  %x = ashr i32 -1, %0
  ret i32 %x
}

; An absolute value is not less than 0, but may be NaN.
; CHECK-LABEL: @absolute(
; CHECK-NEXT:    [[A:%.*]] = call double @llvm.fabs.f64(double %0)
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    [[C:%.*]] = fcmp oge double [[A]], 0.000000e+00
; CHECK-NEXT:    call void @use1(i1 [[C]])
define void @absolute(double %0) {
  %a = call double @llvm.fabs.f64(double %0)
  %b = fcmp olt double %a, 0.0
  call void @use1(i1 %b)
  %c = fcmp ule double 0.0, %a
  call void @use1(i1 %c)
  %d = fcmp oge double %a, 0.0
  call void @use1(i1 %d)
  ret void
}
declare double @llvm.fabs.f64(double)

; CHECK-LABEL: @constant_bits(
; CHECK-NEXT:    call void @use(i32 5)
; CHECK-NEXT:    call void @use(i32 26)
; CHECK-NEXT:    call void @use(i32 32)
; CHECK-NEXT:    call void @use(i32 3)
; CHECK-NEXT:    call void @use(i32 32)
; CHECK-NEXT:    call void @use(i32 2)
; CHECK-NEXT:    call void @use(i32 1144201745)
; CHECK-NEXT:    call void @use(i32 610839776)
; CHECK-NEXT:    call void @use(i32 1073741826)
; CHECK-NEXT:    call void @use(i32 7)
; CHECK-NEXT:    ret void
define void @constant_bits() {
  %a = call i32 @llvm.abs.i32(i32 -5, i1 true)
  call void @use(i32 %a)
  %b = call i32 @llvm.ctlz.i32(i32 40, i1 true)
  call void @use(i32 %b)
  %c = call i32 @llvm.ctlz.i32(i32 0, i1 false)
  call void @use(i32 %c)
  %d = call i32 @llvm.cttz.i32(i32 40, i1 false)
  call void @use(i32 %d)
  %d0 = call i32 @llvm.cttz.i32(i32 0, i1 false)
  call void @use(i32 %d0)
  %e = call i32 @llvm.ctpop.i32(i32 40)
  call void @use(i32 %e)
  %f = call i32 @llvm.bswap.i32(i32 287454020)
  call void @use(i32 %f)
  %g = call i32 @llvm.fshl.i32(i32 19088743, i32 19088743, i32 37)
  call void @use(i32 %g)
  %h = call i32 @llvm.fshr.i32(i32 5, i32 9, i32 2)
  call void @use(i32 %h)
  %i = call i32 @llvm.fshr.i32(i32 5, i32 7, i32 32)
  call void @use(i32 %i)
  ret void
}
declare i32 @llvm.abs.i32(i32, i1)
declare i32 @llvm.ctlz.i32(i32, i1)
declare i32 @llvm.cttz.i32(i32, i1)
declare i32 @llvm.ctpop.i32(i32)
declare i32 @llvm.bswap.i32(i32)
declare i32 @llvm.fshl.i32(i32, i32, i32)
declare i32 @llvm.fshr.i32(i32, i32, i32)

; Neither 4 nor 0 has a bit of the mask.
; CHECK-LABEL: @mask_of_select(
; CHECK-NEXT:    ret i32 0
define i32 @mask_of_select(i1 %0) {
  %x = select i1 %0, i32 4, i32 0
  %y = and i32 %x, 98304
  ret i32 %y
}

; Error numbers as pointers.
; CHECK-LABEL: @constant_addresses(
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    call void @use64(i64 %0)
; CHECK-NEXT:    [[P:%.*]] = inttoptr i32 %1 to ptr
; CHECK-NEXT:    [[I:%.*]] = ptrtoint ptr [[P]] to i32
; CHECK-NEXT:    call void @use(i32 [[I]])
; CHECK-NEXT:    [[A:%.*]] = ptrtoint ptr %2 to i64
; CHECK-NEXT:    [[Q:%.*]] = inttoptr i64 [[A]] to ptr
; CHECK-NEXT:    ret ptr [[Q]]
define ptr @constant_addresses(i64 %0, i32 %1, ptr %2) {
  %a = inttoptr i64 -2 to ptr
  %b = inttoptr i64 -19 to ptr
  %c = icmp eq ptr %a, %b
  call void @use1(i1 %c)
  %d = icmp ugt ptr %a, %b
  call void @use1(i1 %d)
  %e = icmp eq ptr null, %a
  call void @use1(i1 %e)
  %z = inttoptr i64 0 to ptr
  %f = icmp eq ptr %z, null
  call void @use1(i1 %f)
  %p = inttoptr i64 %0 to ptr
  %i = ptrtoint ptr %p to i64
  call void @use64(i64 %i)
  %q = inttoptr i32 %1 to ptr
  %j = ptrtoint ptr %q to i32
  call void @use(i32 %j)
  %k = ptrtoint ptr %2 to i64
  %r = inttoptr i64 %k to ptr
  ret ptr %r
}

; The second select stays for @use, so only a comparison is folded into it.
; CHECK-LABEL: @op_of_select(
; CHECK-NEXT:    [[A:%.*]] = select i1 %0, i32 40, i32 34
; CHECK-NEXT:    call void @use(i32 [[A]])
; CHECK-NEXT:    [[B:%.*]] = select i1 %0, i32 2, i32 7
; CHECK-NEXT:    call void @use(i32 [[B]])
; CHECK-NEXT:    [[C:%.*]] = select i1 %0, i64 -3, i64 5
; CHECK-NEXT:    call void @use64(i64 [[C]])
; CHECK-NEXT:    [[S:%.*]] = select i1 %0, i32 52, i32 46
; CHECK-NEXT:    call void @use(i32 [[S]])
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    [[D:%.*]] = add i32 [[S]], -13
; CHECK-NEXT:    call void @use(i32 [[D]])
; CHECK-NEXT:    ret void
define void @op_of_select(i1 %0) {
  %a = select i1 %0, i32 52, i32 46
  %a1 = add i32 %a, -12
  call void @use(i32 %a1)
  %b = select i1 %0, i32 8, i32 3
  %b1 = sub i32 10, %b
  call void @use(i32 %b1)
  %c = select i1 %0, i32 -3, i32 5
  %c1 = sext i32 %c to i64
  call void @use64(i64 %c1)
  %s = select i1 %0, i32 52, i32 46
  call void @use(i32 %s)
  %s1 = add i32 %s, -12
  %s2 = icmp sgt i32 %s1, 58
  call void @use1(i1 %s2)
  %s3 = add i32 %s, -13
  call void @use(i32 %s3)
  ret void
}

; CHECK-LABEL: @constant_overflow(
; CHECK-NEXT:    call void @use64(i64 96)
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    call void @use64(i64 -1)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    ret void
define void @constant_overflow() {
  %a = call { i64, i1 } @llvm.umul.with.overflow.i64(i64 4, i64 24)
  %a0 = extractvalue { i64, i1 } %a, 0
  call void @use64(i64 %a0)
  %a1 = extractvalue { i64, i1 } %a, 1
  call void @use1(i1 %a1)
  %b = call { i64, i1 } @llvm.umul.with.overflow.i64(i64 -1, i64 -1)
  %b1 = extractvalue { i64, i1 } %b, 1
  call void @use1(i1 %b1)
  %c = call { i64, i1 } @llvm.uadd.with.overflow.i64(i64 -1, i64 1)
  %c1 = extractvalue { i64, i1 } %c, 1
  call void @use1(i1 %c1)
  %d = call { i64, i1 } @llvm.sadd.with.overflow.i64(i64 -1, i64 1)
  %d1 = extractvalue { i64, i1 } %d, 1
  call void @use1(i1 %d1)
  %e = call { i64, i1 } @llvm.usub.with.overflow.i64(i64 3, i64 4)
  %e0 = extractvalue { i64, i1 } %e, 0
  call void @use64(i64 %e0)
  %e1 = extractvalue { i64, i1 } %e, 1
  call void @use1(i1 %e1)
  %f = call { i64, i1 } @llvm.ssub.with.overflow.i64(i64 3, i64 4)
  %f1 = extractvalue { i64, i1 } %f, 1
  call void @use1(i1 %f1)
  %g = call { i64, i1 } @llvm.smul.with.overflow.i64(i64 -9223372036854775808, i64 -1)
  %g1 = extractvalue { i64, i1 } %g, 1
  call void @use1(i1 %g1)
  ret void
}
declare { i64, i1 } @llvm.sadd.with.overflow.i64(i64, i64)
declare { i64, i1 } @llvm.uadd.with.overflow.i64(i64, i64)
declare { i64, i1 } @llvm.ssub.with.overflow.i64(i64, i64)
declare { i64, i1 } @llvm.usub.with.overflow.i64(i64, i64)
declare { i64, i1 } @llvm.smul.with.overflow.i64(i64, i64)
declare { i64, i1 } @llvm.umul.with.overflow.i64(i64, i64)

; Offsets in one object are ordered. Without inbounds, or past the end of a variable, the addition may wrap. An offset may
; be negative.
@ordered = global [2 x ptr] zeroinitializer
; CHECK-LABEL: @order_offsets(
; CHECK-NEXT:    [[Q:%.*]] = getelementptr inbounds i8, ptr %0, i64 8
; CHECK-NEXT:    [[P:%.*]] = getelementptr i8, ptr %0, i64 8
; CHECK-NEXT:    call void @use1(i1 false)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    call void @use1(i1 true)
; CHECK-NEXT:    [[A:%.*]] = icmp
; CHECK-NEXT:    call void @use1(i1 [[A]])
; CHECK-NEXT:    [[B:%.*]] = icmp ugt ptr [[P]], %0
; CHECK-NEXT:    call void @use1(i1 [[B]])
; CHECK-NEXT:    [[C:%.*]] = icmp sgt ptr [[Q]], %0
; CHECK-NEXT:    call void @use1(i1 [[C]])
; CHECK-NEXT:    ret void
define void @order_offsets(ptr %0) {
  %p = getelementptr inbounds i8, ptr %0, i64 8
  %q = getelementptr inbounds i8, ptr %0, i64 -8
  %r = getelementptr i8, ptr %0, i64 8
  %a = icmp ule ptr %p, %0
  call void @use1(i1 %a)
  %b = icmp ugt ptr %0, %q
  call void @use1(i1 %b)
  %c = icmp ult ptr getelementptr (i8, ptr @ordered, i64 8), getelementptr (i8, ptr @ordered, i64 16)
  call void @use1(i1 %c)
  %d = icmp ult ptr @ordered, getelementptr (i8, ptr @ordered, i64 17)
  call void @use1(i1 %d)
  %e = icmp ugt ptr %r, %0
  call void @use1(i1 %e)
  %s = icmp sgt ptr %p, %0
  call void @use1(i1 %s)
  ret void
}

; CHECK-LABEL: @uitofp
; CHECK-NEXT:  %4 = lshr i64 %0, 1
; CHECK-NEXT:  %5 = sitofp i64 %4 to double
; CHECK-NEXT:  call void @usef(double %5)
; CHECK-NEXT:  %6 = zext i32 %1 to i64
; CHECK-NEXT:  %7 = sitofp i64 %6 to double
; CHECK-NEXT:  call void @usef(double %7)
; CHECK-NEXT:  %8 = uitofp i32 %1 to double
; CHECK-NEXT:  call void @usef(double %8)
; CHECK-NEXT:  %9 = lshr <2 x i64> %2, splat (i64 1)
; CHECK-NEXT:  %10 = uitofp <2 x i64> %9 to <2 x double>
; CHECK-NEXT:  ret <2 x double> %10
define <2 x double> @uitofp(i64 %0, i32 %1, <2 x i64> %2) {
  %a = lshr i64 %0, 1
  %b = uitofp i64 %a to double
  call void @usef(double %b)
  %c = zext i32 %1 to i64
  %d = uitofp i64 %c to double
  call void @usef(double %d)
  %e = uitofp i32 %1 to double
  call void @usef(double %e)
  %f = lshr <2 x i64> %2, splat (i64 1)
  %g = uitofp <2 x i64> %f to <2 x double>
  ret <2 x double> %g
}

; CHECK: ![[SWAPPED]] = !{!"branch_weights", i32 1610612736, i32 536870912}
