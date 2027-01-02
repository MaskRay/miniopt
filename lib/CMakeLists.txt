# The core does not depend on LLVM. Support is below IR, and IR below Bitcode and
# Passes, which do not use each other.
add_library(miniopt-core STATIC
  Bitcode/BitcodeImporter.cpp
  Bitcode/BitcodeReader.cpp
  Bitcode/BitcodeWriter.cpp
  IR/DebugRecord.cpp
  IR/DomTree.cpp
  IR/IR.cpp
  IR/Print.cpp
  IR/Verify.cpp
  Passes/CallEffects.cpp
  Passes/CallGraph.cpp
  Passes/ComparisonsToSwitch.cpp
  Passes/ExpandStrcmp.cpp
  Passes/GVN.cpp
  Passes/IndVarWiden.cpp
  Passes/Inliner.cpp
  Passes/InstCombine.cpp
  Passes/JumpThreading.cpp
  Passes/LICM.cpp
  Passes/LoadSpeculation.cpp
  Passes/LoopDeletion.cpp
  Passes/LoopRotate.cpp
  Passes/LoopUnroll.cpp
  Passes/LoopVectorize.cpp
  Passes/Loops.cpp
  Passes/LowerExpect.cpp
  Passes/Mem2Reg.cpp
  Passes/Memory.cpp
  Passes/MemoryRecords.cpp
  Passes/RegisterPromotion.cpp
  Passes/SROA.cpp
  Passes/SSARepair.cpp
  Passes/Scheduler.cpp
  Passes/Simplify.cpp
  Passes/SimplifyCFG.cpp
  Passes/SwitchToLookup.cpp
  Passes/TailCalls.cpp
  Passes/TailRecursion.cpp
  Passes/VectorCosts.cpp
  Support/Parallel.cpp)
target_include_directories(miniopt-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(miniopt-core PRIVATE -Wall -Wextra -fno-exceptions -fno-rtti)
