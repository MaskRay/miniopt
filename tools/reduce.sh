#!/bin/bash
# Reduce a module that miniopt crashes on or miscompiles according to alive-tv.
#   reduce.sh LLVM_BIN ALIVE_TV MINIOPT PASSES INPUT OUTPUT.ll
# With one module argument it is the test that llvm-reduce runs.
if [[ $# == 1 ]]; then
  t=$(mktemp -d); trap 'rm -rf $t' EXIT
  ulimit -v 8000000 -c 0
  $R_LLVM/opt -passes=verify -disable-output $1 2> /dev/null || exit 1
  timeout 20 $R_MINIOPT $1 -o $t/src.bc > /dev/null 2>&1 || exit 1
  timeout 20 $R_MINIOPT -verify -passes=$R_PASSES $1 -o $t/tgt.bc > /dev/null 2>&1 || exit 0
  timeout 20 $R_ALIVE --smt-to=3000 --disable-undef-input $t/src.bc $t/tgt.bc 2> /dev/null |
    grep -q "Transformation doesn't verify"
  exit
fi
export R_LLVM=$1 R_ALIVE=$2 R_MINIOPT=$3 R_PASSES=$4
$1/llvm-reduce -j 8 --test="$(readlink -f "$0")" -o "$6.bc" "$5" && $1/llvm-dis "$6.bc" -o "$6" && rm "$6.bc"
