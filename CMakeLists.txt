cmake_minimum_required(VERSION 3.20)
project(miniopt LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(LLVM REQUIRED CONFIG)
message(STATUS "LLVM ${LLVM_PACKAGE_VERSION} in ${LLVM_DIR}")

# Lets ${tool} include the options struct that ${options}.td declares.
function(add_tool_options tool options)
  set(td ${CMAKE_CURRENT_SOURCE_DIR}/${options}.td)
  set(inc ${CMAKE_CURRENT_BINARY_DIR}/${options}.inc)
  set(tblgen ${LLVM_TOOLS_BINARY_DIR}/llvm-tblgen)
  add_custom_command(OUTPUT ${inc}
    COMMAND ${tblgen} -gen-opt-parser-defs -I${LLVM_BUILD_MAIN_SRC_DIR}/include ${td} -o ${inc}
    DEPENDS ${td} ${tblgen} VERBATIM)
  target_sources(${tool} PRIVATE ${inc})
  target_include_directories(${tool} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
endfunction()

add_compile_options($<IF:$<CXX_COMPILER_ID:GNU>,-Wmissing-declarations,-Wmissing-prototypes>)

add_subdirectory(lib)
add_subdirectory(bridge)
# Frozen: it makes the decisions of miniopt's passes at 4033059, and is not
# updated with them. Build the target llvm-arm there to compare.
add_subdirectory(llvm-arm EXCLUDE_FROM_ALL)
add_subdirectory(bench)
