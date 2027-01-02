; RUN: miniopt -verify -passes=sroa -S %s -o - | FileCheck %s

target datalayout = "e-i64:64-n8:16:32:64"

%pair = type { i32, ptr }

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
declare void @llvm.lifetime.start.p0(ptr)
declare void @use(ptr)
declare void @f()
@g = external global ptr

; A phi where two stores meet, none where the value is not live.
; CHECK-LABEL: @phi
; CHECK-NOT:   alloca
; CHECK:       [[P:%.*]] = phi i32 [ 1, {{.*}} ], [ %1, {{.*}} ]
; CHECK-NEXT:  ret i32 [[P]]
define i32 @phi(i1 %0, i32 %1) {
  %x = alloca i32
  %dead = alloca i32
  call void @llvm.lifetime.start.p0(ptr %x)
  br i1 %0, label %a, label %b
a:
  store i32 1, ptr %x
  store i32 1, ptr %dead
  br label %c
b:
  store i32 %1, ptr %x
  store i32 2, ptr %dead
  br label %c
c:
  %v = load i32, ptr %x
  ret i32 %v
}

; The loop header needs a phi; the first iteration reads arbitrary bits.
; CHECK-LABEL: @loop
; CHECK-NEXT:  [[U:%.*]] = freeze i32 poison
; CHECK:       phi i32 [ [[U]], %1 ], [ [[N:%.*]], %3 ]
; CHECK-NEXT:  [[N]] = add i32
define void @loop(i1 %0) {
  %x = alloca i32
  br label %l
l:
  %v = load i32, ptr %x
  %n = add i32 %v, 1
  store i32 %n, ptr %x
  br i1 %0, label %l, label %e
e:
  ret void
}

; The loads of an uninitialized variable share a freeze in the entry block.
; CHECK-LABEL: @uninitialized
; CHECK-NEXT:  [[U:%.*]] = freeze i32 poison
; CHECK-NEXT:  br i1 %0
; CHECK:       [[V:%.*]] = phi i32 [ [[U]], %2 ], [ %1, %4 ]
; CHECK-NEXT:  [[W:%.*]] = xor i32 [[V]], [[U]]
; CHECK-NEXT:  ret i32 [[W]]
define i32 @uninitialized(i1 %0, i32 %1) {
  %x = alloca i32
  %y = load i32, ptr %x
  br i1 %0, label %a, label %b
a:
  store i32 %1, ptr %x
  br label %b
b:
  %v = load i32, ptr %x
  %w = xor i32 %v, %y
  ret i32 %w
}

; A copy through a slot becomes one access for each field.
; CHECK-LABEL: @fields
; CHECK-NEXT:  [[A:%.*]] = load i32, ptr %0, align 8
; CHECK-NEXT:  [[G:%.*]] = getelementptr inbounds i8, ptr %0, i64 8
; CHECK-NEXT:  [[B:%.*]] = load ptr, ptr [[G]], align 8
; CHECK-NEXT:  store i32 [[A]], ptr [[B]]
; CHECK-NEXT:  ret void
define void @fields(ptr %0) {
  %x = alloca %pair, align 8
  %y = alloca %pair, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %x, ptr align 8 %0, i64 16, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %y, ptr align 8 %x, i64 16, i1 false)
  %a = load i32, ptr %y
  %p = getelementptr %pair, ptr %y, i64 0, i32 1
  %b = load ptr, ptr %p
  store i32 %a, ptr %b
  ret void
}

; CHECK-LABEL: @set
; CHECK-NEXT:  ret i32 16843009
define i32 @set() {
  %x = alloca [4 x i32]
  call void @llvm.memset.p0.i64(ptr %x, i8 1, i64 16, i1 false)
  %p = getelementptr i8, ptr %x, i64 8
  %v = load i32, ptr %p
  ret i32 %v
}

; An integer and a pointer of the same width share a value; i1 has padding.
; CHECK-LABEL: @cast
; CHECK-NEXT:  [[C:%.*]] = ptrtoint ptr %0 to i64
; CHECK-NEXT:  ret i64 [[C]]
define i64 @cast(ptr %0) {
  %x = alloca i64
  store ptr %0, ptr %x
  %v = load i64, ptr %x
  ret i64 %v
}

; CHECK-LABEL: @padding
; CHECK:       alloca
; CHECK:       call void @llvm.memcpy
define i1 @padding(ptr %0) {
  %x = alloca i8
  call void @llvm.memcpy.p0.p0.i64(ptr %x, ptr %0, i64 1, i1 false)
  %v = load i1, ptr %x
  ret i1 %v
}

; An overlap keeps its part in memory; the other field is promoted.
; CHECK-LABEL: @overlap
; CHECK-NEXT:  [[X:%.*]] = alloca [8 x i8]
; CHECK-NEXT:  store double %0, ptr [[X]]
; CHECK-NEXT:  [[H:%.*]] = getelementptr inbounds i8, ptr [[X]], i64 4
; CHECK-NEXT:  [[V:%.*]] = load float, ptr [[H]]
; CHECK-NEXT:  [[S:%.*]] = fadd float [[V]], 7.000000e+00
define float @overlap(double %0) {
  %x = alloca [2 x i64]
  store double %0, ptr %x
  %p = getelementptr i8, ptr %x, i64 8
  store float 7.0, ptr %p
  %h = getelementptr i8, ptr %x, i64 4
  %v = load float, ptr %h
  %w = load float, ptr %p
  %s = fadd float %v, %w
  ret float %s
}

; One integer holds the overlapping parts. Poison in one of them must not reach
; the others.
; CHECK-LABEL: @parts
; CHECK-NEXT:  [[P:%.*]] = ptrtoint ptr %0 to i64
; CHECK-NEXT:  [[F:%.*]] = freeze i8 %1
; CHECK-NEXT:  [[Z:%.*]] = zext i8 [[F]] to i64
; CHECK-NEXT:  [[S:%.*]] = shl i64 [[Z]], 8
; CHECK-NEXT:  [[W:%.*]] = freeze i64 [[P]]
; CHECK-NEXT:  [[A:%.*]] = and i64 [[W]], -65281
; CHECK-NEXT:  [[O:%.*]] = or i64 [[A]], [[S]]
; CHECK-NEXT:  inttoptr i64 [[O]] to ptr
define i32 @parts(ptr %0, i8 %1) {
  %y = alloca [2 x i64]
  %x = getelementptr i8, ptr %y, i64 8
  store ptr %0, ptr %x
  %x1 = getelementptr i8, ptr %x, i64 1
  store i8 %1, ptr %x1
  %l = load i32, ptr %x
  %x4 = getelementptr i8, ptr %x, i64 4
  %h = load i32, ptr %x4
  %s = add i32 %l, %h
  ret i32 %s
}

; No store writes bytes 1, 2 and 7, so the masks do not keep them.
; CHECK-LABEL: @unwritten_parts
; CHECK-NEXT:  [[P:%.*]] = freeze i64 poison
; CHECK-NEXT:  [[A:%.*]] = freeze i8 %0
; CHECK-NEXT:  [[B:%.*]] = zext i8 [[A]] to i64
; CHECK-NEXT:  [[U:%.*]] = freeze i64 [[P]]
; CHECK-NEXT:  [[V:%.*]] = and i64 [[U]], 72057594021150720
; CHECK-NEXT:  [[W:%.*]] = or i64 [[V]], [[B]]
; CHECK-NEXT:  [[C:%.*]] = freeze i32 %1
; CHECK-NEXT:  [[D:%.*]] = zext i32 [[C]] to i64
; CHECK-NEXT:  [[E:%.*]] = shl i64 [[D]], 24
; CHECK-NEXT:  [[F:%.*]] = freeze i64 [[W]]
; CHECK-NEXT:  [[G:%.*]] = and i64 [[F]], 255
; CHECK-NEXT:  [[H:%.*]] = or i64 [[G]], [[E]]
; CHECK-NEXT:  ret i64 [[H]]
define i64 @unwritten_parts(i8 %0, i32 %1) {
  %x = alloca i64
  store i8 %0, ptr %x
  %x3 = getelementptr i8, ptr %x, i64 3
  store i32 %1, ptr %x3
  %a = load i64, ptr %x
  ret i64 %a
}

; No access of the whole slot, and a part with padding bits.
; CHECK-LABEL: @not_parts
; CHECK-COUNT-2: = alloca
define void @not_parts(i32 %0, i32 %1, ptr %2) {
  %x = alloca i64
  %y = alloca i32
  %x2 = getelementptr i8, ptr %x, i64 2
  %x4 = getelementptr i8, ptr %x, i64 4
  store i32 %0, ptr %x
  store i32 %1, ptr %x2
  store i32 %0, ptr %x4
  %a = load i32, ptr %x2
  store volatile i32 %a, ptr %2
  store i32 %0, ptr %y
  %b = load i7, ptr %y
  store volatile i7 %b, ptr %2
  ret void
}

; These uses keep the slot: a call, volatile, an unknown offset, out of bounds.
; CHECK-LABEL: @keep
; CHECK-COUNT-4: alloca
define void @keep(i64 %0) {
  %a = alloca i32
  %b = alloca i32
  %c = alloca [4 x i32]
  %d = alloca i32
  call void @use(ptr %a)
  store volatile i32 0, ptr %b
  %p = getelementptr i32, ptr %c, i64 %0
  store i32 0, ptr %p
  %q = getelementptr i8, ptr %d, i64 2
  store i32 0, ptr %q
  ret void
}

; A struct is loaded and stored by fields, also a nested one. The elements of
; the vector in the result are written one by one.
; CHECK-LABEL: @structs
; CHECK-NEXT:  [[P:%.*]] = freeze <2 x float> poison
; CHECK-NEXT:  [[N:%.*]] = extractvalue { <2 x float>, { float, i32 } } %0, 1
; CHECK-NEXT:  [[F:%.*]] = extractvalue { float, i32 } [[N]], 0
; CHECK-NEXT:  [[V:%.*]] = insertelement <2 x float> [[P]], float %1, i64 0
; CHECK-NEXT:  [[W:%.*]] = insertelement <2 x float> [[V]], float [[F]], i64 1
; CHECK-NEXT:  [[R:%.*]] = insertvalue { <2 x float>, float } poison, <2 x float> [[W]], 0
; CHECK-NEXT:  [[S:%.*]] = insertvalue { <2 x float>, float } [[R]], float [[F]], 1
; CHECK-NEXT:  ret { <2 x float>, float } [[S]]
define { <2 x float>, float } @structs({ <2 x float>, { float, i32 } } %0, float %1) {
  %x = alloca { <2 x float>, { float, i32 } }, align 8
  %y = alloca [4 x float], align 4
  store { <2 x float>, { float, i32 } } %0, ptr %x, align 8
  %x1 = getelementptr i8, ptr %x, i64 8
  %f = load float, ptr %x1, align 8
  %y1 = getelementptr i8, ptr %y, i64 4
  %y2 = getelementptr i8, ptr %y, i64 8
  store float %1, ptr %y, align 4
  store float %f, ptr %y1, align 4
  store float %f, ptr %y2, align 4
  %r = load { <2 x float>, float }, ptr %y, align 4
  ret { <2 x float>, float } %r
}

; CHECK-LABEL: @elements
; CHECK-NEXT:  [[E:%.*]] = extractelement <4 x i16> %0, i64 3
; CHECK-NEXT:  ret i16 [[E]]
define i16 @elements(<4 x i16> %0) {
  %x = alloca <4 x i16>, align 8
  store <4 x i16> %0, ptr %x, align 8
  %x3 = getelementptr i8, ptr %x, i64 6
  %e = load i16, ptr %x3, align 2
  ret i16 %e
}

; The fields share the slot with an integer.
; CHECK-LABEL: @fields_of_integer
; CHECK-NEXT:  [[L:%.*]] = trunc i64 %0 to i32
; CHECK-NEXT:  insertvalue { i32, i32 } poison, i32 [[L]], 0
; CHECK-NEXT:  [[S:%.*]] = lshr i64 %0, 32
; CHECK-NEXT:  trunc i64 [[S]] to i32
define { i32, i32 } @fields_of_integer(i64 %0) {
  %x = alloca i64, align 8
  store i64 %0, ptr %x, align 8
  %v = load { i32, i32 }, ptr %x, align 8
  ret { i32, i32 } %v
}

; memset writes a vector of equal elements.
; CHECK-LABEL: @filled_vectors
; CHECK-NEXT:  [[A:%.*]] = insertelement <8 x i16> splat (i16 257), i16 %0, i64 3
; CHECK-NEXT:  store <8 x i16> [[A]], ptr %1
; CHECK-NEXT:  [[B:%.*]] = insertelement <4 x float> zeroinitializer, float %2, i64 2
; CHECK-NEXT:  store <4 x float> [[B]], ptr %1
; CHECK-NEXT:  [[C:%.*]] = insertelement <2 x ptr> splat (ptr null), ptr %1, i64 1
; CHECK-NEXT:  store <2 x ptr> [[C]], ptr %1
; CHECK-NEXT:  ret void
define void @filled_vectors(i16 %0, ptr %1, float %2) {
  %x = alloca <8 x i16>
  %y = alloca <4 x float>
  %z = alloca <2 x ptr>
  call void @llvm.memset.p0.i64(ptr %x, i8 1, i64 16, i1 false)
  %x3 = getelementptr i8, ptr %x, i64 6
  store i16 %0, ptr %x3
  %a = load <8 x i16>, ptr %x
  store <8 x i16> %a, ptr %1
  call void @llvm.memset.p0.i64(ptr %y, i8 0, i64 16, i1 false)
  %y2 = getelementptr i8, ptr %y, i64 8
  store float %2, ptr %y2
  %b = load <4 x float>, ptr %y
  store <4 x float> %b, ptr %1
  call void @llvm.memset.p0.i64(ptr %z, i8 0, i64 16, i1 false)
  %z1 = getelementptr i8, ptr %z, i64 8
  store ptr %1, ptr %z1
  %c = load <2 x ptr>, ptr %z
  store <2 x ptr> %c, ptr %1
  ret void
}

; A vector of pointers that are not null, elements that are no whole number of bytes or larger than a constant, a part of
; the vector, and a byte that is not constant.
; CHECK-LABEL: @not_filled_vectors
; CHECK-COUNT-5: call void @llvm.memset
define void @not_filled_vectors(ptr %0, i8 %1) {
  %v = alloca <2 x ptr>
  %w = alloca <16 x i12>
  %x = alloca <2 x i128>
  %y = alloca <4 x i32>
  %z = alloca <4 x i32>
  call void @llvm.memset.p0.i64(ptr %v, i8 1, i64 16, i1 false)
  call void @llvm.memset.p0.i64(ptr %w, i8 1, i64 24, i1 false)
  call void @llvm.memset.p0.i64(ptr %x, i8 1, i64 32, i1 false)
  call void @llvm.memset.p0.i64(ptr %y, i8 1, i64 8, i1 false)
  call void @llvm.memset.p0.i64(ptr %z, i8 %1, i64 16, i1 false)
  %a = load <2 x ptr>, ptr %v
  store <2 x ptr> %a, ptr %0
  %b = load <16 x i12>, ptr %w
  store <16 x i12> %b, ptr %0
  %c = load <2 x i128>, ptr %x
  store <2 x i128> %c, ptr %0
  %d = load <4 x i32>, ptr %y
  store <4 x i32> %d, ptr %0
  %e = load <4 x i32>, ptr %z
  store <4 x i32> %e, ptr %0
  ret void
}

; Between two elements, of another type, and an element that does not start at a
; byte in the vector.
; CHECK-LABEL: @not_elements
; CHECK-COUNT-3: = alloca
define void @not_elements(<8 x i16> %0, <2 x i31> %1, ptr %2) {
  %x = alloca <8 x i16>, align 8
  %y = alloca <8 x i16>, align 8
  %z = alloca <2 x i31>, align 8
  store <8 x i16> %0, ptr %x, align 8
  store <8 x i16> %0, ptr %y, align 8
  store <2 x i31> %1, ptr %z, align 8
  %x3 = getelementptr i8, ptr %x, i64 3
  %e = load i16, ptr %x3, align 1
  %f = load i8, ptr %y, align 1
  %g = load i31, ptr %z, align 8
  store volatile i16 %e, ptr %2
  store volatile i8 %f, ptr %2
  store volatile i31 %g, ptr %2
  ret void
}

; std::min of two slots: both are loaded, then neither is needed.
; CHECK-LABEL: @select_of_slots
; CHECK-NEXT:  [[C:%.*]] = icmp slt i32 %0, %1
; CHECK-NEXT:  [[V:%.*]] = select i1 [[C]], i32 %0, i32 %1
; CHECK-NEXT:  [[W:%.*]] = select i1 [[C]], i32 %0, i32 %1
; CHECK-NEXT:  [[S:%.*]] = add i32 [[V]], [[W]]
; CHECK-NEXT:  ret i32 [[S]]
define i32 @select_of_slots(i32 %0, i32 %1) {
  %x = alloca i32
  %y = alloca [2 x i32]
  %y1 = getelementptr i8, ptr %y, i64 4
  store i32 %0, ptr %x
  store i32 %1, ptr %y1
  %c = icmp slt i32 %0, %1
  %p = select i1 %c, ptr %x, ptr %y1
  %v = load i32, ptr %p, !range !0
  %w = load i32, ptr %p, align 16
  %s = add i32 %v, %w
  ret i32 %s
}
!0 = !{i32 0, i32 9}

; std::clamp: a select of a select, which has a load of its own.
; CHECK-LABEL: @select_of_select
; CHECK-NEXT:  [[C:%.*]] = icmp slt i32 %0, %1
; CHECK-NEXT:  [[V:%.*]] = select i1 [[C]], i32 %1, i32 %0
; CHECK-NEXT:  [[D:%.*]] = icmp slt i32 %2, [[V]]
; CHECK-NEXT:  [[W:%.*]] = select i1 [[C]], i32 %1, i32 %0
; CHECK-NEXT:  [[X:%.*]] = select i1 [[D]], i32 %2, i32 [[W]]
; CHECK-NEXT:  ret i32 [[X]]
define i32 @select_of_select(i32 %0, i32 %1, i32 %2) {
  %x = alloca i32
  %y = alloca i32
  %z = alloca i32
  store i32 %0, ptr %x
  store i32 %1, ptr %y
  store i32 %2, ptr %z
  %c = icmp slt i32 %0, %1
  %p = select i1 %c, ptr %y, ptr %x
  %v = load i32, ptr %p
  %d = icmp slt i32 %2, %v
  %q = select i1 %d, ptr %z, ptr %p
  %w = load i32, ptr %q
  ret i32 %w
}

; The slots stay, so do the loads, without what holds for the selected one only.
; CHECK-LABEL: @select_of_kept_slots
; CHECK:       load i32, ptr %{{.*}}, align 4{{$}}
; CHECK-NEXT:  load i32, ptr %{{.*}}, align 8{{$}}
; CHECK-NEXT:  select i1 %0, i32
define i32 @select_of_kept_slots(i1 %0) {
  %x = alloca i32, align 4
  %y = alloca i32, align 8
  call void @escape(ptr %x, ptr %y)
  %p = select i1 %0, ptr %x, ptr %y
  %v = load i32, ptr %p, align 16, !range !0
  ret i32 %v
}
declare void @escape(ptr, ptr)

; The first load may be of more than what follows %y1, the second is volatile, the
; next two may be of an invalid address and the last one is stored to.
; CHECK-LABEL: @select_stays
; CHECK:       [[P:%.*]] = select
; CHECK-NEXT:  load i64, ptr [[P]]
; CHECK:       [[P:%.*]] = select
; CHECK-NEXT:  load volatile i32, ptr [[P]]
; CHECK:       [[P:%.*]] = select
; CHECK-NEXT:  load i32, ptr [[P]]
; CHECK-NEXT:  [[P:%.*]] = select
; CHECK-NEXT:  load i32, ptr [[P]]
; CHECK:       [[P:%.*]] = select
; CHECK-NEXT:  store i32 1, ptr [[P]]
define i64 @select_stays(i1 %0, ptr %1) {
  %x = alloca i64
  %y = alloca i64
  %y1 = getelementptr i8, ptr %y, i64 4
  store i64 1, ptr %x
  store i64 2, ptr %y
  %p = select i1 %0, ptr %x, ptr %y1
  %v = load i64, ptr %p
  %a = alloca i32
  store i32 1, ptr %a
  %b = alloca i32
  store i32 1, ptr %b
  %q = select i1 %0, ptr %a, ptr %b
  %w = load volatile i32, ptr %q
  %c = alloca i32
  store i32 1, ptr %c
  %r = select i1 %0, ptr %c, ptr %1
  %z = load i32, ptr %r
  %r2 = select i1 %0, ptr %1, ptr %c
  %z2 = load i32, ptr %r2
  %d = alloca i32
  %s = select i1 %0, ptr %d, ptr %d
  store i32 1, ptr %s
  %e = load volatile i32, ptr %d
  ret i64 %v
}

; Only the first bytes are accessed, but the address is known elsewhere.
; CHECK-LABEL: @address_stored
; CHECK:       [[A:%.*]] = alloca i32
; CHECK-NEXT:  [[B:%.*]] = alloca [4 x i32]
; CHECK:       store ptr [[A]], ptr @g
; CHECK:       store ptr [[B]], ptr @g
; CHECK:       load i32, ptr [[A]]
define i32 @address_stored(i32 %0) {
  %a = alloca i32
  %b = alloca [4 x i32]
  store i32 %0, ptr %a
  store ptr %a, ptr @g
  %b2 = getelementptr i8, ptr %b, i64 8
  store i32 %0, ptr %b2
  store ptr %b, ptr @g
  call void @f()
  %v = load i32, ptr %a
  %w = load i32, ptr %b2
  %r = add i32 %v, %w
  ret i32 %r
}

; The slices are not found in the order of their offsets.
; CHECK-LABEL: @parts_backwards
; CHECK-NEXT:  sub i32 %1, %0
define i32 @parts_backwards(i32 %0, i32 %1) {
  %a = alloca [3 x i32]
  %p = getelementptr i8, ptr %a, i64 8
  %q = getelementptr i8, ptr %a, i64 4
  store i32 %0, ptr %q
  store i32 %1, ptr %p
  %v = load i32, ptr %p
  %w = load i32, ptr %q
  %r = sub i32 %v, %w
  ret i32 %r
}

; CHECK-LABEL: @copy_within
; CHECK-NEXT:  [[A:%.*]] = alloca [4 x i32]
; CHECK-NEXT:  [[P:%.*]] = getelementptr i8, ptr [[A]], i64 8
; CHECK:       call void @llvm.memcpy.p0.p0.i64(ptr [[A]], ptr [[P]], i64 4, i1 false)
define i32 @copy_within(i32 %0) {
  %a = alloca [4 x i32]
  %p = getelementptr i8, ptr %a, i64 8
  store i32 %0, ptr %p
  call void @llvm.memcpy.p0.p0.i64(ptr %a, ptr %p, i64 4, i1 false)
  %v = load i32, ptr %a
  ret i32 %v
}

; Each field gets a phi, not the struct.
; CHECK-LABEL: @struct_phi
; CHECK:       phi i64
; CHECK-NEXT:  phi i64
define i64 @struct_phi(i1 %0, { i64, i64 } %1, { i64, i64 } %2) {
  %a = alloca { i64, i64 }
  store { i64, i64 } %1, ptr %a
  br i1 %0, label %t, label %e
t:
  store { i64, i64 } %2, ptr %a
  br label %e
e:
  %v = load { i64, i64 }, ptr %a
  %r = extractvalue { i64, i64 } %v, 1
  ret i64 %r
}

; As an i64, %0 would be poison as a whole if one of its elements is.
; CHECK-LABEL: @part_of_vector
; CHECK-NOT:   freeze
; CHECK:       ret
define <2 x i32> @part_of_vector(<4 x i16> %0, i32 %1) {
  %a = alloca i64
  store <4 x i16> %0, ptr %a
  %p = getelementptr i8, ptr %a, i64 4
  store i32 %1, ptr %p
  %v = load <2 x i32>, ptr %a
  ret <2 x i32> %v
}

; A bitcast converts between vectors, and between a vector and a double.
; CHECK-LABEL: @vectors
; CHECK-NEXT:  [[V:%.*]] = bitcast <16 x i8> %0 to <4 x i32>
; CHECK-NEXT:  ret <4 x i32> [[V]]
define <4 x i32> @vectors(<16 x i8> %0) {
  %a = alloca [16 x i8], align 16
  store <16 x i8> %0, ptr %a, align 16
  %v = load <4 x i32>, ptr %a, align 16
  ret <4 x i32> %v
}

; CHECK-LABEL: @vector_as_double
; CHECK-NEXT:  [[V:%.*]] = bitcast <2 x float> %0 to double
; CHECK-NEXT:  ret double [[V]]
define double @vector_as_double(<2 x float> %0) {
  %a = alloca [8 x i8], align 8
  store <2 x float> %0, ptr %a, align 8
  %v = load double, ptr %a, align 8
  ret double %v
}

; As a <4 x i32>, %1 would have four poison elements if one is.
; CHECK-LABEL: @smallest_elements
; CHECK-NEXT:  ret <16 x i8> %1
define <16 x i8> @smallest_elements(<4 x i32> %0, <16 x i8> %1) {
  %a = alloca [16 x i8], align 16
  store <4 x i32> %0, ptr %a, align 16
  store <16 x i8> %1, ptr %a, align 16
  %v = load <16 x i8>, ptr %a, align 16
  ret <16 x i8> %v
}

; CHECK-LABEL: @smaller_than_double
; CHECK-NEXT:  ret <2 x float> %1
define <2 x float> @smaller_than_double(double %0, <2 x float> %1) {
  %a = alloca [8 x i8], align 8
  store double %0, ptr %a, align 8
  store <2 x float> %1, ptr %a, align 8
  %v = load <2 x float>, ptr %a, align 8
  ret <2 x float> %v
}

; CHECK-LABEL: @smaller_than_integer
; CHECK-NEXT:  ret <4 x i16> %1
define <4 x i16> @smaller_than_integer(i64 %0, <4 x i16> %1) {
  %a = alloca i64, align 8
  store i64 %0, ptr %a, align 8
  store <4 x i16> %1, ptr %a, align 8
  %v = load <4 x i16>, ptr %a, align 8
  ret <4 x i16> %v
}

; Only an i64 could hold the pointer and the vector.
; CHECK-LABEL: @vector_and_pointer
; CHECK:       = alloca
; CHECK:       load <4 x i16>, ptr
define <4 x i16> @vector_and_pointer(i64 %0, ptr %1, <4 x i16> %2) {
  %a = alloca i64, align 8
  store i64 %0, ptr %a, align 8
  store ptr %1, ptr %a, align 8
  store <4 x i16> %2, ptr %a, align 8
  %v = load <4 x i16>, ptr %a, align 8
  ret <4 x i16> %v
}

; CHECK-LABEL: @part_of_smaller_elements
; CHECK:       = alloca
define <4 x i32> @part_of_smaller_elements(<16 x i8> %0, i32 %1) {
  %a = alloca [16 x i8], align 16
  store <16 x i8> %0, ptr %a, align 16
  %p = getelementptr i8, ptr %a, i64 4
  store i32 %1, ptr %p, align 4
  %v = load <4 x i32>, ptr %a, align 16
  ret <4 x i32> %v
}

; No bitcast converts pointers.
; CHECK-LABEL: @vector_of_pointers
; CHECK:       load i64, ptr
; CHECK:       load <2 x i64>, ptr
define i64 @vector_of_pointers(<1 x ptr> %0, <2 x ptr> %1, ptr %2) {
  %a = alloca [8 x i8], align 8
  %b = alloca [16 x i8], align 16
  store <1 x ptr> %0, ptr %a, align 8
  store <2 x ptr> %1, ptr %b, align 16
  %v = load i64, ptr %a, align 8
  %w = load <2 x i64>, ptr %b, align 16
  store <2 x i64> %w, ptr %2, align 16
  ret i64 %v
}

; Whoever reads the copy reads the constant.
; CHECK-LABEL: @copied_constant
; CHECK-NEXT:    [[P:%.*]] = getelementptr i8, ptr @table, i64 %0
; CHECK-NEXT:    [[A:%.*]] = load i32, ptr [[P]], align 4
; CHECK-NEXT:    call void @read(ptr @table)
; CHECK-NEXT:    call void @llvm.memcpy.p0.p0.i64(ptr %1, ptr @table, i64 16, i1 false)
; CHECK-NEXT:    [[Q:%.*]] = getelementptr i8, ptr @text, i64 %0
; CHECK-NEXT:    [[B:%.*]] = load i32, ptr [[Q]], align 1
; CHECK-NEXT:    [[C:%.*]] = call i32 @strcmp(ptr @text, ptr %1)
; CHECK-NEXT:    call void @values(i32 [[A]], i32 [[B]], i32 [[C]])
@table = internal constant [4 x i32] [i32 1, i32 2, i32 3, i32 4], align 4
@text = internal constant [8 x i8] c"example\00", align 1
@variable = global [8 x i8] zeroinitializer
declare void @read(ptr captures(none)) memory(read)
declare void @writes(ptr captures(none))
declare void @keeps(ptr) memory(read)
declare ptr @strcpy(ptr, ptr)
declare i32 @strcmp(ptr, ptr) memory(read)
declare void @values(i32, i32, i32)
define void @copied_constant(i64 %0, ptr %1) {
  %a = alloca [4 x i32], align 4
  %b = alloca [8 x i8], align 4
  call void @llvm.lifetime.start.p0(ptr %a)
  call void @llvm.memcpy.p0.p0.i64(ptr %a, ptr @table, i64 16, i1 false)
  %p = getelementptr i8, ptr %a, i64 %0
  %v = load i32, ptr %p, align 4
  call void @read(ptr %a)
  call void @llvm.memcpy.p0.p0.i64(ptr %1, ptr %a, i64 16, i1 false)
  %c = call ptr @strcpy(ptr %b, ptr @text)
  %q = getelementptr i8, ptr %c, i64 %0
  %w = load i32, ptr %q, align 4
  %r = call i32 @strcmp(ptr %b, ptr %1)
  call void @values(i32 %v, i32 %w, i32 %r)
  ret void
}

; The constant is less aligned than the slot.
; CHECK-LABEL: @copied_by_memmove
; CHECK-NEXT:    call void @llvm.memcpy.p0.p0.i64(ptr align 8 %0, ptr align 4 @table, i64 16, i1 false)
; CHECK-NEXT:    call void @llvm.memmove.p0.p0.i64(ptr align 2 %0, ptr align 2 @table, i64 16, i1 false)
; CHECK-NEXT:    ret void
define void @copied_by_memmove(ptr %0) {
  %a = alloca [4 x i32], align 16
  call void @llvm.memmove.p0.p0.i64(ptr align 16 %a, ptr align 4 @table, i64 16, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %0, ptr align 16 %a, i64 16, i1 false)
  call void @llvm.memmove.p0.p0.i64(ptr align 2 %0, ptr align 2 %a, i64 16, i1 false)
  ret void
}

; Of these, the first is too large, the second and the seventh need a larger
; alignment, and the constant of the third can change. Others are written twice, kept,
; written by a call, or have a volatile access.
; CHECK-LABEL: @not_the_constant
; CHECK-COUNT-8: = alloca
; CHECK-COUNT-3: call void @read(ptr %{{[0-9]+}})
; CHECK:         load i8, ptr %
; CHECK:         call void @keeps(ptr %{{[0-9]+}})
; CHECK:         call void @writes(ptr %{{[0-9]+}})
; CHECK:         call i32 @strcmp(ptr align 8 captures(none) %{{[0-9]+}}
; CHECK:         call void @llvm.memcpy.p0.p0.i64(ptr @variable, ptr %{{[0-9]+}}, i64 8, i1 true)
define i8 @not_the_constant(i64 %0) {
  %a = alloca [9 x i8]
  %b = alloca [8 x i8], align 8
  %c = alloca [8 x i8]
  %d = alloca [8 x i8]
  %e = alloca [8 x i8]
  %f = alloca [8 x i8]
  %g = alloca [8 x i8], align 8
  %h = alloca [8 x i8]
  %copy = call ptr @strcpy(ptr %a, ptr @text)
  call void @llvm.memcpy.p0.p0.i64(ptr %b, ptr @text, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %c, ptr @variable, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr @text, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr @table, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr @text, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %f, ptr @text, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %g, ptr @text, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %h, ptr @text, i64 8, i1 false)
  call void @read(ptr %a)
  call void @read(ptr %b)
  call void @read(ptr %c)
  %p = getelementptr i8, ptr %d, i64 %0
  %v = load i8, ptr %p
  call void @keeps(ptr %e)
  call void @writes(ptr %f)
  %r = call i32 @strcmp(ptr align 8 captures(none) %g, ptr @variable)
  call void @values(i32 %r, i32 0, i32 0)
  call void @llvm.memcpy.p0.p0.i64(ptr @variable, ptr %h, i64 8, i1 true)
  ret i8 %v
}

; An i48 has a size of 8 but accesses 6 bytes, so it covers the slot of 6 bytes without padding.
; CHECK-LABEL: @six_bytes
; CHECK-NOT:     alloca
; CHECK:         [[H:%.*]] = shl i48 {{.*}}, 16
; CHECK:         [[V:%.*]] = or i48 {{.*}}, [[H]]
; CHECK-NEXT:    ret i48 [[V]]
define i48 @six_bytes(i8 %0, i32 %1) {
  %x = alloca [6 x i8]
  %y = alloca i48
  store i8 %0, ptr %x
  %p = getelementptr i8, ptr %x, i64 1
  store i8 0, ptr %p
  %q = getelementptr i8, ptr %x, i64 2
  store i32 %1, ptr %q
  %v = load i48, ptr %x
  store i48 %v, ptr %x
  call void @llvm.memcpy.p0.p0.i64(ptr %y, ptr %x, i64 6, i1 false)
  %w = load i48, ptr %y
  ret i48 %w
}

; The store of an i24 replaces the lower half of the i48.
; CHECK-LABEL: @three_bytes
; CHECK-NOT:     alloca
; CHECK:         ret i48
define i48 @three_bytes(i48 %0, i24 %1) {
  %x = alloca [6 x i8]
  store i48 %0, ptr %x
  store i24 %1, ptr %x
  %v = load i48, ptr %x
  ret i48 %v
}

; The copies are memsets, also of a part. The slot is gone.
; CHECK-LABEL: @copies_of_memset(
; CHECK-NEXT:    call void @llvm.memset.p0.i64(ptr align 8 %0, i8 7, i64 200, i1 false)
; CHECK-NEXT:    call void @llvm.memset.p0.i64(ptr align 1 %1, i8 7, i64 %2, i1 false)
; CHECK-NEXT:    ret void
define void @copies_of_memset(ptr %0, ptr %1, i64 %2) {
  %a = alloca [200 x i8], align 8
  call void @llvm.lifetime.start.p0(ptr %a)
  call void @llvm.memset.p0.i64(ptr align 8 %a, i8 7, i64 200, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %0, ptr align 8 %a, i64 200, i1 false)
  %b = getelementptr i8, ptr %a, i64 100
  call void @llvm.memmove.p0.p0.i64(ptr align 1 %1, ptr align 4 %b, i64 %2, i1 false)
  call void @llvm.lifetime.end.p0(ptr %a)
  ret void
}

; Another write, a callee that writes, one that keeps the address, a copy within the slot, a volatile copy, a byte that is
; not constant.
; CHECK-LABEL: @no_copies_of_memset(
; CHECK-COUNT-6: call void @llvm.memcpy
; CHECK:         ret void
define void @no_copies_of_memset(ptr %0, i8 %1, i64 %2) {
  %a = alloca [200 x i8]
  call void @llvm.memset.p0.i64(ptr %a, i8 0, i64 200, i1 false)
  %a1 = getelementptr i8, ptr %a, i64 %2
  store i8 1, ptr %a1
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %a, i64 200, i1 false)
  %b = alloca [200 x i8]
  call void @llvm.memset.p0.i64(ptr %b, i8 0, i64 200, i1 false)
  call void @writes(ptr %b)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %b, i64 200, i1 false)
  %c = alloca [200 x i8]
  call void @llvm.memset.p0.i64(ptr %c, i8 0, i64 200, i1 false)
  call void @keeps(ptr %c)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %c, i64 200, i1 false)
  %d = alloca [200 x i8]
  call void @llvm.memset.p0.i64(ptr %d, i8 0, i64 100, i1 false)
  %d1 = getelementptr i8, ptr %d, i64 %2
  call void @llvm.memcpy.p0.p0.i64(ptr %d1, ptr %0, i64 10, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %d, i64 200, i1 false)
  %e = alloca [200 x i8]
  call void @llvm.memset.p0.i64(ptr %e, i8 %1, i64 200, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %e, i64 200, i1 false)
  ret void
}
; CHECK-LABEL: @volatile_copy_of_memset(
; CHECK:         call void @llvm.memcpy.p0.p0.i64(ptr %0, {{.*}}, i1 true)
define void @volatile_copy_of_memset(ptr %0) {
  %a = alloca [200 x i8]
  call void @llvm.memset.p0.i64(ptr %a, i8 0, i64 200, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %a, i64 200, i1 true)
  ret void
}
declare void @llvm.lifetime.end.p0(ptr)

; Nothing writes the padding, so it is not copied. The second slot is written through %b1.
; CHECK-LABEL: @copied_padding(
; CHECK-NEXT:    [[B:%.*]] = alloca
; CHECK-NEXT:    store i8 %1, ptr %0, align 4
; CHECK-NEXT:    [[P:%.*]] = getelementptr inbounds i8, ptr %0, i64 4
; CHECK-NEXT:    store i32 %2, ptr [[P]], align 4
; CHECK-NEXT:    [[B1:%.*]] = getelementptr
; CHECK-NEXT:    store i8 1, ptr [[B1]]
; CHECK-NEXT:    call void @llvm.memcpy.p0.p0.i64(ptr {{.*}}%0, ptr {{.*}}[[B]], i64 200, i1 false)
; CHECK-NEXT:    ret void
define void @copied_padding(ptr %0, i8 %1, i32 %2, i64 %3) {
  %a = alloca { i8, i32 }, align 4
  %b = alloca [200 x i8]
  store i8 %1, ptr %a, align 4
  %a1 = getelementptr i8, ptr %a, i64 4
  store i32 %2, ptr %a1, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %0, ptr align 4 %a, i64 8, i1 false)
  %b1 = getelementptr i8, ptr %b, i64 %3
  store i8 1, ptr %b1
  call void @llvm.memcpy.p0.p0.i64(ptr %0, ptr %b, i64 200, i1 false)
  ret void
}
