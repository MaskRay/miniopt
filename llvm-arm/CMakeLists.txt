# miniopt's instcombine, GVN and LICM written against LLVM IR.
add_executable(llvm-arm llvm-arm.cpp Analysis.cpp GVN.cpp InstCombine.cpp
  LICM.cpp Simplify.cpp  ${PROJECT_SOURCE_DIR}/bench/Counters.cpp)
add_tool_options(llvm-arm LLVMArmOptions)
target_include_directories(llvm-arm PRIVATE ${PROJECT_SOURCE_DIR}/bench)
target_include_directories(llvm-arm SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFS NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_definitions(llvm-arm PRIVATE ${LLVM_DEFS})
target_compile_options(llvm-arm PRIVATE -Wall -Wextra -fno-exceptions)
if(NOT LLVM_ENABLE_RTTI)
  target_compile_options(llvm-arm PRIVATE -fno-rtti)
endif()
llvm_map_components_to_libnames(LLVM_LIBS BitReader BitWriter Core IRReader Option Support)
target_link_libraries(llvm-arm PRIVATE miniopt-core ${LLVM_LIBS})
