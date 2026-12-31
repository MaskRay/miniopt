# Arms A and B: LLVM IR passes, measured inside the process.
add_executable(llvm-bench LLVMBench.cpp Counters.cpp)
add_tool_options(llvm-bench LLVMBenchOptions)
target_include_directories(llvm-bench SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFS NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_definitions(llvm-bench PRIVATE ${LLVM_DEFS})
if(NOT LLVM_ENABLE_RTTI)
  target_compile_options(llvm-bench PRIVATE -fno-rtti)
endif()
llvm_map_components_to_libnames(LLVM_LIBS
  AllTargetsAsmParsers AllTargetsCodeGens AllTargetsDescs AllTargetsInfos
  Analysis BitReader BitWriter Core IRReader Option Passes Support Target TargetParser)
target_link_libraries(llvm-bench PRIVATE ${LLVM_LIBS})

add_executable(trace-variables TraceVariables.cpp)
add_tool_options(trace-variables TraceVariablesOptions)
target_include_directories(trace-variables SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_compile_definitions(trace-variables PRIVATE ${LLVM_DEFS})
if(NOT LLVM_ENABLE_RTTI)
  target_compile_options(trace-variables PRIVATE -fno-rtti)
endif()
llvm_map_components_to_libnames(LLVM_LIBS BitReader BitWriter Core IRReader Option Support)
target_link_libraries(trace-variables PRIVATE ${LLVM_LIBS})
