; An empty identification block, and a module with an abbreviation without
; operands and a record that uses it.
; RUN: printf 'BC\300\336\065\014\000\000\001\000\000\000\000\000\000\000\041\014\000\000\001\000\000\000\002\004\000\000' > %t.bc
; RUN: miniopt %t.bc -o /dev/null 2>&1 | FileCheck %s

; CHECK: not optimized: malformed bitstream
