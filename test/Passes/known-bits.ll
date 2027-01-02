; RUN: miniopt -verify -passes=instcombine -S %s -o - | FileCheck %s

; Arithmetic that is truncated is done in the narrow type, without flags.
; CHECK-LABEL: @narrow_ops(
; CHECK-NEXT:    [[A:%.*]] = add i8 %0, %1
; CHECK-NEXT:    [[B:%.*]] = mul i8 [[A]], -24
; CHECK-NEXT:    [[C:%.*]] = trunc i16 %2 to i8
; CHECK-NEXT:    [[D:%.*]] = sub i8 [[B]], [[C]]
; CHECK-NEXT:    [[E:%.*]] = xor i8 [[D]], 77
; CHECK-NEXT:    [[F:%.*]] = shl i8 [[E]], 3
; CHECK-NEXT:    ret i8 [[F]]
define i8 @narrow_ops(i8 %0, i8 %1, i16 %2) {
  %a = zext i8 %0 to i32
  %b = sext i8 %1 to i32
  %c = sext i16 %2 to i32
  %d = add nsw i32 %a, %b
  %e = mul nsw i32 %d, 1000
  %f = sub nsw i32 %e, %c
  %g = xor i32 %f, 77
  %h = shl nuw i32 %g, 3
  %i = trunc i32 %h to i8
  ret i8 %i
}

; CHECK-LABEL: @narrow_select(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %1 to i16
; CHECK-NEXT:    [[B:%.*]] = select i1 %0, i16 [[A]], i16 %2
; CHECK-NEXT:    [[C:%.*]] = lshr i16 [[B]], 3
; CHECK-NEXT:    [[D:%.*]] = zext i8 %1 to i16
; CHECK-NEXT:    [[E:%.*]] = or i16 [[C]], [[D]]
; CHECK-NEXT:    ret i16 [[E]]
define i16 @narrow_select(i1 %0, i8 %1, i16 %2) {
  %a = zext i8 %1 to i32
  %b = zext i16 %2 to i32
  %s = select i1 %0, i32 %a, i32 %b
  %l = ashr i32 %s, 3
  %r = or i32 %l, %a
  %t = trunc i32 %r to i16
  ret i16 %t
}

; A right shift brings in bits from above, a left shift by the width is not one, and a sum with another user stays.
; CHECK-LABEL: @keep_shift(
; CHECK-NEXT:    [[A:%.*]] = zext i16 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = add i32 [[A]], 1
; CHECK-NEXT:    [[C:%.*]] = lshr i32 [[B]], 3
; CHECK-NEXT:    [[D:%.*]] = trunc i32 [[C]] to i8
; CHECK-NEXT:    ret i8 [[D]]
define i8 @keep_shift(i16 %0) {
  %a = zext i16 %0 to i32
  %b = add i32 %a, 1
  %c = lshr i32 %b, 3
  %t = trunc i32 %c to i8
  ret i8 %t
}

; CHECK-LABEL: @keep_shl(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = zext i8 %1 to i32
; CHECK-NEXT:    [[C:%.*]] = shl i32 [[A]], 8
; CHECK-NEXT:    [[D:%.*]] = add i32 [[B]], [[C]]
; CHECK-NEXT:    [[E:%.*]] = trunc i32 [[D]] to i8
; CHECK-NEXT:    ret i8 [[E]]
define i8 @keep_shl(i8 %0, i8 %1) {
  %a = zext i8 %0 to i32
  %b = zext i8 %1 to i32
  %c = shl i32 %a, 8
  %d = add i32 %b, %c
  %t = trunc i32 %d to i8
  ret i8 %t
}

; CHECK-LABEL: @keep_used(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = add i32 [[A]], 1
; CHECK-NEXT:    store i32 [[B]], ptr %1, align 4
; CHECK-NEXT:    [[C:%.*]] = trunc i32 [[B]] to i8
; CHECK-NEXT:    ret i8 [[C]]
define i8 @keep_used(i8 %0, ptr %1) {
  %a = zext i8 %0 to i32
  %b = add i32 %a, 1
  store i32 %b, ptr %1, align 4
  %t = trunc i32 %b to i8
  ret i8 %t
}

; Of a shift in 64 bits, 32 are enough if the truncation keeps none above them.
; CHECK-LABEL: @high(
; CHECK-NEXT:    [[A:%.*]] = sext i16 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = mul i32 [[A]], 32767
; CHECK-NEXT:    [[C:%.*]] = lshr i32 [[B]], 16
; CHECK-NEXT:    [[D:%.*]] = trunc i32 [[C]] to i16
; CHECK-NEXT:    ret i16 [[D]]
define i16 @high(i16 %0) {
  %a = sext i16 %0 to i64
  %b = mul i64 %a, 32767
  %c = ashr i64 %b, 16
  %t = trunc i64 %c to i16
  ret i16 %t
}

; CHECK-LABEL: @too_high(
; CHECK-NEXT:    [[A:%.*]] = sext i16 %0 to i64
; CHECK-NEXT:    [[B:%.*]] = mul i64 [[A]], 32767
; CHECK-NEXT:    [[C:%.*]] = lshr i64 [[B]], 17
; CHECK-NEXT:    [[D:%.*]] = trunc i64 [[C]] to i16
; CHECK-NEXT:    ret i16 [[D]]
define i16 @too_high(i16 %0) {
  %a = sext i16 %0 to i64
  %b = mul i64 %a, 32767
  %c = lshr i64 %b, 17
  %t = trunc i64 %c to i16
  ret i16 %t
}

; Values without sign bit are unsigned.
; CHECK-LABEL: @nonnegative(
; CHECK-NEXT:    [[A:%.*]] = lshr i32 %0, 1
; CHECK-NEXT:    [[B:%.*]] = zext i8 %1 to i32
; CHECK-NEXT:    [[C:%.*]] = udiv i32 [[A]], [[B]]
; CHECK-NEXT:    [[D:%.*]] = urem i32 [[A]], [[B]]
; CHECK-NEXT:    [[E:%.*]] = lshr i32 %0, 3
; CHECK-NEXT:    [[F:%.*]] = xor i32 [[C]], [[D]]
; CHECK-NEXT:    [[G:%.*]] = xor i32 [[F]], [[E]]
; CHECK-NEXT:    ret i32 [[G]]
define i32 @nonnegative(i32 %0, i8 %1) {
  %a = lshr i32 %0, 1
  %b = zext i8 %1 to i32
  %c = sdiv i32 %a, %b
  %d = srem i32 %a, %b
  %e = ashr exact i32 %a, 2
  %x = xor i32 %c, %d
  %y = xor i32 %x, %e
  ret i32 %y
}

; CHECK-LABEL: @maybe_negative(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %1 to i32
; CHECK-NEXT:    [[B:%.*]] = sdiv i32 %0, [[A]]
; CHECK-NEXT:    [[C:%.*]] = srem i32 [[A]], %0
; CHECK-NEXT:    [[D:%.*]] = ashr i32 %0, 2
; CHECK-NEXT:    [[E:%.*]] = xor i32 [[B]], [[C]]
; CHECK-NEXT:    [[F:%.*]] = xor i32 [[E]], [[D]]
; CHECK-NEXT:    ret i32 [[F]]
define i32 @maybe_negative(i32 %0, i8 %1) {
  %b = zext i8 %1 to i32
  %c = sdiv i32 %0, %b
  %d = srem i32 %b, %0
  %e = ashr i32 %0, 2
  %x = xor i32 %c, %d
  %y = xor i32 %x, %e
  ret i32 %y
}

; A counter that starts at 0 is not negative, nor is what is computed from it without signed wrap.
; CHECK-LABEL: @counter(
; CHECK-NOT:     {{ashr|sdiv|srem i32 .*, 7}}
; CHECK:         ret void
define void @counter(ptr %0, i1 %1, i32 %2) {
  br label %loop
loop:
  %i = phi i32 [ 0, %3 ], [ %j, %loop ]
  %a = add nsw i32 %i, 3
  %a1 = ashr i32 %a, 1
  store volatile i32 %a1, ptr %0
  %b = mul nsw i32 %i, %a
  %b1 = ashr i32 %b, 1
  store volatile i32 %b1, ptr %0
  %c = shl nsw i32 %i, %2
  %c1 = ashr i32 %c, 1
  store volatile i32 %c1, ptr %0
  %d = sdiv i32 %i, 5
  %d1 = srem i32 %d, 7
  store volatile i32 %d1, ptr %0
  %e = srem i32 %i, %2
  %e1 = ashr i32 %e, 1
  store volatile i32 %e1, ptr %0
  %u = urem i32 %i, %2
  %u1 = ashr i32 %u, 1
  store volatile i32 %u1, ptr %0
  %f = ashr i32 %i, %2
  %f1 = ashr i32 %f, 1
  store volatile i32 %f1, ptr %0
  %g = select i1 %1, i32 %i, i32 9
  %g1 = ashr i32 %g, 1
  store volatile i32 %g1, ptr %0
  %j = add nsw i32 %i, 1
  %x = icmp eq i32 %j, %2
  br i1 %x, label %exit, label %loop
exit:
  ret void
}

; The sign is not known if a counter may wrap or starts at or steps by an unknown number, if the result may wrap, or if
; an operand may be negative.
; CHECK-LABEL: @signed_counters(
; CHECK-COUNT-9: ashr i32
; CHECK-NOT:     lshr
define void @signed_counters(ptr %0, i1 %1, i32 %2) {
  br label %loop
loop:
  %i = phi i32 [ 0, %3 ], [ %i1, %loop ]
  %j = phi i32 [ %2, %3 ], [ %j1, %loop ]
  %k = phi i32 [ 0, %3 ], [ %k1, %loop ]
  %n = phi i32 [ 0, %3 ], [ %n1, %loop ]
  %a = ashr i32 %i, 1
  store volatile i32 %a, ptr %0
  %b = ashr i32 %j, 1
  store volatile i32 %b, ptr %0
  %c = ashr i32 %k, 1
  store volatile i32 %c, ptr %0
  %d = mul i32 %n, 3
  %d1 = ashr i32 %d, 1
  store volatile i32 %d1, ptr %0
  %e = shl i32 %n, %2
  %e1 = ashr i32 %e, 1
  store volatile i32 %e1, ptr %0
  %f = mul nsw i32 %n, %2
  %f1 = ashr i32 %f, 1
  store volatile i32 %f1, ptr %0
  %g = sdiv i32 %n, %2
  %g1 = ashr i32 %g, 1
  store volatile i32 %g1, ptr %0
  %h = select i1 %1, i32 %n, i32 %2
  %h1 = ashr i32 %h, 1
  store volatile i32 %h1, ptr %0
  %l = sub nsw i32 %n, 9
  %l1 = ashr i32 %l, 1
  store volatile i32 %l1, ptr %0
  %i1 = add i32 %i, 1
  %j1 = add nsw i32 %j, 1
  %k1 = add nsw i32 %k, %2
  %n1 = add nsw i32 %n, 1
  %x = icmp eq i32 %n1, %2
  br i1 %x, label %exit, label %loop
exit:
  ret void
}

; X - X / Y * Y, of which nothing else is used.
; CHECK-LABEL: @remainder(
; CHECK-NEXT:    [[A:%.*]] = srem i32 %0, %1
; CHECK-NEXT:    [[B:%.*]] = urem i32 [[A]], 10
; CHECK-NEXT:    ret i32 [[B]]
define i32 @remainder(i32 %0, i32 %1) {
  %d = sdiv i32 %0, %1
  %m = mul i32 %d, %1
  %r = sub i32 %0, %m
  %e = udiv i32 %r, 10
  %n = mul i32 %e, 10
  %s = sub i32 %r, %n
  ret i32 %s
}

; CHECK-LABEL: @other_dividend(
; CHECK-NEXT:    [[A:%.*]] = sdiv i32 %0, %1
; CHECK-NEXT:    [[B:%.*]] = mul i32 [[A]], %1
; CHECK-NEXT:    [[C:%.*]] = sub i32 %1, [[B]]
; CHECK-NEXT:    ret i32 [[C]]
define i32 @other_dividend(i32 %0, i32 %1) {
  %d = sdiv i32 %0, %1
  %m = mul i32 %d, %1
  %r = sub i32 %1, %m
  ret i32 %r
}

; CHECK-LABEL: @used_quotient(
; CHECK-NEXT:    [[A:%.*]] = sdiv i32 %0, %1
; CHECK-NEXT:    [[B:%.*]] = mul i32 [[A]], %1
; CHECK-NEXT:    [[C:%.*]] = sub i32 %0, [[B]]
; CHECK-NEXT:    [[D:%.*]] = xor i32 [[C]], [[A]]
; CHECK-NEXT:    ret i32 [[D]]
define i32 @used_quotient(i32 %0, i32 %1) {
  %d = sdiv i32 %0, %1
  %m = mul i32 %d, %1
  %r = sub i32 %0, %m
  %x = xor i32 %r, %d
  ret i32 %x
}

; A mask of all bits that may be set goes, one with a bit less stays.
; CHECK-LABEL: @bits_zext(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = and i32 [[A]], 127
; CHECK-NEXT:    [[C:%.*]] = sub i32 [[A]], [[B]]
; CHECK-NEXT:    ret i32 [[C]]
define i32 @bits_zext(i8 %0) {
  %v = zext i8 %0 to i32
  %m = and i32 %v, 255
  %n = and i32 %v, 127
  %r = sub i32 %m, %n
  ret i32 %r
}

; CHECK-LABEL: @bits_sext(
; CHECK-NEXT:    [[A:%.*]] = and i8 %0, -4
; CHECK-NEXT:    [[B:%.*]] = sext i8 [[A]] to i32
; CHECK-NEXT:    [[C:%.*]] = and i32 [[B]], 2147483644
; CHECK-NEXT:    [[D:%.*]] = sub i32 [[B]], [[C]]
; CHECK-NEXT:    ret i32 [[D]]
define i32 @bits_sext(i8 %0) {
  %a = and i8 %0, -4
  %v = sext i8 %a to i32
  %m = and i32 %v, -4
  %n = and i32 %v, 2147483644
  %r = sub i32 %m, %n
  ret i32 %r
}

; CHECK-LABEL: @bits_or(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = or i32 [[A]], 768
; CHECK-NEXT:    [[C:%.*]] = and i32 [[B]], 511
; CHECK-NEXT:    [[D:%.*]] = sub i32 [[B]], [[C]]
; CHECK-NEXT:    ret i32 [[D]]
define i32 @bits_or(i8 %0) {
  %a = zext i8 %0 to i32
  %v = or i32 %a, 768
  %m = and i32 %v, 1023
  %n = and i32 %v, 511
  %r = sub i32 %m, %n
  ret i32 %r
}

; CHECK-LABEL: @bits_select(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %1 to i32
; CHECK-NEXT:    [[B:%.*]] = add i32 [[A]], 256
; CHECK-NEXT:    [[C:%.*]] = select i1 %0, i32 [[B]], i32 1024
; CHECK-NEXT:    [[D:%.*]] = and i32 [[C]], 1023
; CHECK-NEXT:    [[E:%.*]] = sub i32 [[C]], [[D]]
; CHECK-NEXT:    ret i32 [[E]]
define i32 @bits_select(i1 %0, i8 %1) {
  %a = zext i8 %1 to i32
  %b = add i32 %a, 256
  %v = select i1 %0, i32 %b, i32 1024
  %m = and i32 %v, 2047
  %n = and i32 %v, 1023
  %r = sub i32 %m, %n
  ret i32 %r
}

; CHECK-LABEL: @bits_add(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = zext i8 %1 to i32
; CHECK-NEXT:    [[C:%.*]] = shl i32 [[A]], 2
; CHECK-NEXT:    [[D:%.*]] = shl i32 [[B]], 2
; CHECK-NEXT:    [[E:%.*]] = add i32 [[C]], [[D]]
; CHECK-NEXT:    [[F:%.*]] = and i32 [[E]], 1020
; CHECK-NEXT:    [[G:%.*]] = sub i32 [[E]], [[F]]
; CHECK-NEXT:    ret i32 [[G]]
define i32 @bits_add(i8 %0, i8 %1) {
  %a = zext i8 %0 to i32
  %b = zext i8 %1 to i32
  %c = shl i32 %a, 2
  %d = shl i32 %b, 2
  %v = add i32 %c, %d
  %m = and i32 %v, 2044
  %n = and i32 %v, 1020
  %r = sub i32 %m, %n
  ret i32 %r
}

; CHECK-LABEL: @bits_mul(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = zext i8 %1 to i32
; CHECK-NEXT:    [[C:%.*]] = shl i32 [[A]], 1
; CHECK-NEXT:    [[D:%.*]] = shl i32 [[B]], 2
; CHECK-NEXT:    [[E:%.*]] = mul i32 [[C]], [[D]]
; CHECK-NEXT:    [[F:%.*]] = and i32 [[E]], 262136
; CHECK-NEXT:    [[G:%.*]] = sub i32 [[E]], [[F]]
; CHECK-NEXT:    ret i32 [[G]]
define i32 @bits_mul(i8 %0, i8 %1) {
  %a = zext i8 %0 to i32
  %b = zext i8 %1 to i32
  %c = shl i32 %a, 1
  %d = shl i32 %b, 2
  %v = mul i32 %c, %d
  %m = and i32 %v, 524280
  %n = and i32 %v, 262136
  %r = sub i32 %m, %n
  ret i32 %r
}

; CHECK-LABEL: @bits_div(
; CHECK-NEXT:    [[A:%.*]] = zext i8 %0 to i32
; CHECK-NEXT:    [[B:%.*]] = udiv i32 [[A]], %1
; CHECK-NEXT:    [[C:%.*]] = urem i32 [[B]], 5
; CHECK-NEXT:    [[D:%.*]] = shl i32 [[C]], 4
; CHECK-NEXT:    [[E:%.*]] = and i32 [[D]], 48
; CHECK-NEXT:    [[F:%.*]] = sub i32 [[D]], [[E]]
; CHECK-NEXT:    ret i32 [[F]]
define i32 @bits_div(i8 %0, i32 %1) {
  %a = zext i8 %0 to i32
  %b = udiv i32 %a, %1
  %c = urem i32 %b, 5
  %v = shl i32 %c, 4
  %m = and i32 %v, 112
  %n = and i32 %v, 48
  %r = sub i32 %m, %n
  ret i32 %r
}

; CHECK-LABEL: @bits_shift(
; CHECK-NEXT:    [[A:%.*]] = lshr i32 %0, 20
; CHECK-NEXT:    [[B:%.*]] = shl i32 [[A]], 21
; CHECK-NEXT:    [[C:%.*]] = ashr i32 [[B]], 3
; CHECK-NEXT:    [[D:%.*]] = and i32 [[C]], 2147221504
; CHECK-NEXT:    [[E:%.*]] = sub i32 [[C]], [[D]]
; CHECK-NEXT:    ret i32 [[E]]
define i32 @bits_shift(i32 %0) {
  %a = lshr i32 %0, 20
  %b = shl i32 %a, 21
  %v = ashr i32 %b, 3
  %m = and i32 %v, -262144
  %n = and i32 %v, 2147221504
  %r = sub i32 %m, %n
  ret i32 %r
}

; A constant with a bit that is not set.
; CHECK-LABEL: @never_equal(
; CHECK-NEXT:    ret i1 false
define i1 @never_equal(i32 %0) {
  %a = shl i32 %0, 2
  %c = icmp eq i32 %a, 6
  ret i1 %c
}

; CHECK-LABEL: @maybe_equal(
; CHECK-NEXT:    [[A:%.*]] = shl i32 %0, 2
; CHECK-NEXT:    [[B:%.*]] = icmp ne i32 [[A]], 8
; CHECK-NEXT:    ret i1 [[B]]
define i1 @maybe_equal(i32 %0) {
  %a = shl i32 %0, 2
  %c = icmp ne i32 %a, 8
  ret i1 %c
}

; CHECK-LABEL: @always_different(
; CHECK-NEXT:    ret i1 true
define i1 @always_different(i32 %0) {
  %a = shl i32 %0, 2
  %c = icmp ne i32 %a, 6
  ret i1 %c
}

; The constant is shifted back. If it loses bits, the result is known.
; CHECK-LABEL: @shifted_lt(
; CHECK-NEXT:    [[A:%.*]] = icmp ult i32 %0, 40
; CHECK-NEXT:    ret i1 [[A]]
define i1 @shifted_lt(i32 %0) {
  %a = lshr i32 %0, 3
  %c = icmp slt i32 %a, 5
  ret i1 %c
}

; CHECK-LABEL: @shifted_gt(
; CHECK-NEXT:    [[A:%.*]] = icmp ugt i32 %0, 47
; CHECK-NEXT:    ret i1 [[A]]
define i1 @shifted_gt(i32 %0) {
  %a = lshr i32 %0, 3
  %c = icmp ugt i32 %a, 5
  ret i1 %c
}

; CHECK-LABEL: @shifted_out(
; CHECK-NEXT:    ret i1 true
define i1 @shifted_out(i32 %0) {
  %a = lshr i32 %0, 3
  %c = icmp ult i32 %a, 536870913
  ret i1 %c
}

; CHECK-LABEL: @negative_constant(
; CHECK-NEXT:    ret i1 true
define i1 @negative_constant(i32 %0) {
  %a = lshr i32 %0, 3
  %c = icmp sgt i32 %a, -5
  ret i1 %c
}

; CHECK-LABEL: @exact_division(
; CHECK-NEXT:    [[A:%.*]] = icmp slt i32 %0, -120
; CHECK-NEXT:    ret i1 [[A]]
define i1 @exact_division(i32 %0) {
  %a = sdiv exact i32 %0, 24
  %c = icmp slt i32 %a, -5
  ret i1 %c
}

; CHECK-LABEL: @exact_overflow(
; CHECK-NEXT:    [[A:%.*]] = sdiv exact i32 %0, 24
; CHECK-NEXT:    [[B:%.*]] = icmp eq i32 [[A]], 100000000
; CHECK-NEXT:    ret i1 [[B]]
define i1 @exact_overflow(i32 %0) {
  %a = sdiv exact i32 %0, 24
  %c = icmp eq i32 %a, 100000000
  ret i1 %c
}

; CHECK-LABEL: @negative_division(
; CHECK-NEXT:    [[A:%.*]] = sdiv exact i32 %0, -24
; CHECK-NEXT:    [[B:%.*]] = icmp slt i32 [[A]], -5
; CHECK-NEXT:    ret i1 [[B]]
define i1 @negative_division(i32 %0) {
  %a = sdiv exact i32 %0, -24
  %c = icmp slt i32 %a, -5
  ret i1 %c
}

; CHECK-LABEL: @rounded_division(
; CHECK-NEXT:    [[A:%.*]] = sdiv i32 %0, 24
; CHECK-NEXT:    [[B:%.*]] = icmp slt i32 [[A]], -5
; CHECK-NEXT:    ret i1 [[B]]
define i1 @rounded_division(i32 %0) {
  %a = sdiv i32 %0, 24
  %c = icmp slt i32 %a, -5
  ret i1 %c
}

; A test of bits needs no shift and no remainder.
; CHECK-LABEL: @masked(
; CHECK-NEXT:    [[A:%.*]] = and i32 %0, 327680
; CHECK-NEXT:    [[B:%.*]] = icmp eq i32 [[A]], 262144
; CHECK-NEXT:    ret i1 [[B]]
define i1 @masked(i32 %0) {
  %a = lshr i32 %0, 16
  %b = and i32 %a, 5
  %c = icmp eq i32 %b, 4
  ret i1 %c
}

; CHECK-LABEL: @masked_partly(
; CHECK-NEXT:    [[A:%.*]] = and i32 %0, 1073741824
; CHECK-NEXT:    [[B:%.*]] = icmp eq i32 [[A]], 0
; CHECK-NEXT:    ret i1 [[B]]
define i1 @masked_partly(i32 %0) {
  %a = lshr i32 %0, 28
  %b = and i32 %a, 20
  %c = icmp eq i32 %b, 0
  ret i1 %c
}

; CHECK-LABEL: @masked_high(
; CHECK-NEXT:    [[A:%.*]] = and i32 %0, -1073741824
; CHECK-NEXT:    [[B:%.*]] = icmp ne i32 [[A]], 0
; CHECK-NEXT:    ret i1 [[B]]
define i1 @masked_high(i32 %0) {
  %a = lshr i32 %0, 28
  %b = and i32 %a, 12
  %c = icmp ne i32 %b, 0
  ret i1 %c
}

; CHECK-LABEL: @multiple(
; CHECK-NEXT:    [[A:%.*]] = and i32 %0, 3
; CHECK-NEXT:    [[B:%.*]] = icmp eq i32 [[A]], 0
; CHECK-NEXT:    ret i1 [[B]]
define i1 @multiple(i32 %0) {
  %a = srem i32 %0, 4
  %c = icmp eq i32 %a, 0
  ret i1 %c
}

; CHECK-LABEL: @no_multiple(
; CHECK-NEXT:    [[A:%.*]] = srem i32 %0, 4
; CHECK-NEXT:    [[B:%.*]] = icmp eq i32 [[A]], 1
; CHECK-NEXT:    ret i1 [[B]]
define i1 @no_multiple(i32 %0) {
  %a = srem i32 %0, 4
  %c = icmp eq i32 %a, 1
  ret i1 %c
}

; CHECK-LABEL: @multiple_of_6(
; CHECK-NEXT:    [[A:%.*]] = srem i32 %0, 6
; CHECK-NEXT:    [[B:%.*]] = icmp eq i32 [[A]], 0
; CHECK-NEXT:    ret i1 [[B]]
define i1 @multiple_of_6(i32 %0) {
  %a = srem i32 %0, 6
  %c = icmp eq i32 %a, 0
  ret i1 %c
}

; Comparisons of [0, 31] with constants outside it are known, the next two are not and become unsigned. If the sign bit
; may be set, only an unsigned one is known, and a signed one stays.
; CHECK-LABEL: @compare_range(
; CHECK-NEXT:    [[A:%.*]] = and i32 %0, 31
; CHECK-NEXT:    store volatile i1 false, ptr %1
; CHECK-NEXT:    store volatile i1 false, ptr %1
; CHECK-NEXT:    store volatile i1 true, ptr %1
; CHECK-NEXT:    store volatile i1 true, ptr %1
; CHECK-NEXT:    store volatile i1 true, ptr %1
; CHECK-NEXT:    [[B:%.*]] = icmp ugt i32 [[A]], 30
; CHECK-NEXT:    store volatile i1 [[B]], ptr %1
; CHECK-NEXT:    [[C:%.*]] = icmp ult i32 [[A]], 31
; CHECK-NEXT:    store volatile i1 [[C]], ptr %1
; CHECK-NEXT:    [[D:%.*]] = and i32 %0, -2147483617
; CHECK-NEXT:    [[E:%.*]] = icmp slt i32 [[D]], 32
; CHECK-NEXT:    store volatile i1 [[E]], ptr %1
; CHECK-NEXT:    store volatile i1 true, ptr %1
; CHECK-NEXT:    ret void
define void @compare_range(i32 %0, ptr %1) {
  %a = and i32 %0, 31
  %c1 = icmp slt i32 %a, 0
  store volatile i1 %c1, ptr %1
  %c2 = icmp ugt i32 %a, 31
  store volatile i1 %c2, ptr %1
  %c3 = icmp ult i32 %a, 32
  store volatile i1 %c3, ptr %1
  %c4 = icmp sgt i32 %a, -1
  store volatile i1 %c4, ptr %1
  %c5 = icmp slt i32 %a, 32
  store volatile i1 %c5, ptr %1
  %c6 = icmp ugt i32 %a, 30
  store volatile i1 %c6, ptr %1
  %c7 = icmp slt i32 %a, 31
  store volatile i1 %c7, ptr %1
  %b = and i32 %0, -2147483617
  %c8 = icmp slt i32 %b, 32
  store volatile i1 %c8, ptr %1
  %c9 = icmp ult i32 %b, -2147483616
  store volatile i1 %c9, ptr %1
  ret void
}

; Comparisons that have the same result for each shift are known. The last three differ for 1 << 31, 1 << 1 and 1 << 31.
; CHECK-LABEL: @compare_shifts(
; CHECK-NEXT:    store volatile i1 true, ptr %1
; CHECK-NEXT:    [[A:%.*]] = shl i32 1, %0
; CHECK-NEXT:    [[D:%.*]] = add i32 [[A]], -1
; CHECK-NEXT:    store volatile i1 true, ptr %1
; CHECK-NEXT:    store volatile i1 false, ptr %1
; CHECK-NEXT:    [[B:%.*]] = icmp sgt i32 [[A]], 0
; CHECK-NEXT:    store volatile i1 [[B]], ptr %1
; CHECK-NEXT:    [[C:%.*]] = icmp eq i32 [[A]], 2
; CHECK-NEXT:    store volatile i1 [[C]], ptr %1
; CHECK-NEXT:    [[E:%.*]] = icmp ult i32 [[D]], 2147483647
; CHECK-NEXT:    store volatile i1 [[E]], ptr %1
; CHECK-NEXT:    ret void
define void @compare_shifts(i32 %0, ptr %1) {
  %a = shl i32 -1, %0
  %c1 = icmp slt i32 %a, 0
  store volatile i1 %c1, ptr %1
  %b = shl i32 1, %0
  %d = add i32 %b, -1
  %c2 = icmp sgt i32 %d, -2
  store volatile i1 %c2, ptr %1
  %c3 = icmp eq i32 %b, 3
  store volatile i1 %c3, ptr %1
  %c4 = icmp sgt i32 %b, 0
  store volatile i1 %c4, ptr %1
  %c5 = icmp eq i32 %b, 2
  store volatile i1 %c5, ptr %1
  %c6 = icmp ult i32 %d, 2147483647
  store volatile i1 %c6, ptr %1
  ret void
}

; No string is longer than half of the address space.
; CHECK-LABEL: @string_lengths(
; CHECK:         [[D:%.*]] = icmp ugt i64 %{{.*}}, -2
; CHECK-NEXT:    call void @four(i1 false, i1 true, i1 false, i1 [[D]])
define void @string_lengths(ptr %0, i64 %1) {
  %a = call i64 @strlen(ptr %0)
  %b = call i64 @strnlen(ptr %0, i64 %1)
  %c = call i64 @other(ptr %0)
  %a1 = icmp eq i64 %a, -1
  %b1 = icmp sgt i64 %b, -1
  %b2 = icmp ugt i64 %b, -2
  %c1 = icmp ugt i64 %c, -2
  call void @four(i1 %a1, i1 %b1, i1 %b2, i1 %c1)
  ret void
}
declare i64 @strlen(ptr)
declare i64 @strnlen(ptr, i64)
declare i64 @other(ptr)
declare void @four(i1, i1, i1, i1)
