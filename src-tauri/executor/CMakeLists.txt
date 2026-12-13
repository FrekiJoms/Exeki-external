cmake_minimum_required(VERSION 3.21)
project(exeki_executor LANGUAGES C CXX)

# The payload and the injector are deployed as standalone Windows binaries. Use
# the static CRT so neither depends on a redistributable being present.
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(EXEKI_LUAU_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/vendor/luau)
set(EXEKI_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include)

# ---------------------------------------------------------------------------
# Vendored Roblox-patched Luau. The tree is checked in because the client's VM
# ABI differs from upstream Luau (encrypted object fields, Roblox-specific
# opcodes and runtime sentinels).
# ---------------------------------------------------------------------------
set(LUAU_COMMON_SOURCES
  ${EXEKI_LUAU_ROOT}/Common/src/BytecodeWire.cpp
  ${EXEKI_LUAU_ROOT}/Common/src/StringUtils.cpp
  ${EXEKI_LUAU_ROOT}/Common/src/TimeTrace.cpp
)
set(LUAU_AST_SOURCES
  ${EXEKI_LUAU_ROOT}/Ast/src/Allocator.cpp
  ${EXEKI_LUAU_ROOT}/Ast/src/Ast.cpp
  ${EXEKI_LUAU_ROOT}/Ast/src/Confusables.cpp
  ${EXEKI_LUAU_ROOT}/Ast/src/Cst.cpp
  ${EXEKI_LUAU_ROOT}/Ast/src/Lexer.cpp
  ${EXEKI_LUAU_ROOT}/Ast/src/Location.cpp
  ${EXEKI_LUAU_ROOT}/Ast/src/Parser.cpp
  ${EXEKI_LUAU_ROOT}/Ast/src/PrettyPrinter.cpp
)
set(LUAU_BYTECODE_SOURCES
  ${EXEKI_LUAU_ROOT}/Bytecode/src/BytecodeBuilder.cpp
  ${EXEKI_LUAU_ROOT}/Bytecode/src/BytecodeGraph.cpp
)
set(LUAU_COMPILER_SOURCES
  ${EXEKI_LUAU_ROOT}/Compiler/src/BuiltinFolding.cpp
  ${EXEKI_LUAU_ROOT}/Compiler/src/Builtins.cpp
  ${EXEKI_LUAU_ROOT}/Compiler/src/Compiler.cpp
  ${EXEKI_LUAU_ROOT}/Compiler/src/ConstantFolding.cpp
  ${EXEKI_LUAU_ROOT}/Compiler/src/CostModel.cpp
  ${EXEKI_LUAU_ROOT}/Compiler/src/lcode.cpp
  ${EXEKI_LUAU_ROOT}/Compiler/src/TableShape.cpp
  ${EXEKI_LUAU_ROOT}/Compiler/src/Types.cpp
  ${EXEKI_LUAU_ROOT}/Compiler/src/ValueTracking.cpp
)
set(LUAU_VM_SOURCES
  ${EXEKI_LUAU_ROOT}/VM/src/lapi.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/laux.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lbaselib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lbitlib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lbuffer.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lbuflib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lbuiltins.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lclass.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lclasslib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lcorolib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/ldblib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/ldebug.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/ldo.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lfunc.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lgc.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lgcdebug.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/linit.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lintlib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lmathlib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lmem.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lnumprint.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lobject.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/loslib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lperf.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lstate.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lstring.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lstrlib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/ltable.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/ltablib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/ltm.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/ludata.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lutf8lib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lveclib.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lvmexecute.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lvmload.cpp
  ${EXEKI_LUAU_ROOT}/VM/src/lvmutils.cpp
)

function(exeki_luau_target name)
  add_library(${name} STATIC ${ARGN})
  target_include_directories(${name} PUBLIC
    ${EXEKI_LUAU_ROOT}
    ${EXEKI_LUAU_ROOT}/Common/include
    ${EXEKI_LUAU_ROOT}/Ast/include
    ${EXEKI_LUAU_ROOT}/Bytecode/include
    ${EXEKI_LUAU_ROOT}/Bytecode/src
    ${EXEKI_LUAU_ROOT}/Compiler/include
    ${EXEKI_LUAU_ROOT}/VM/include
    ${EXEKI_LUAU_ROOT}/VM/src
  )
  target_compile_features(${name} PUBLIC cxx_std_17)
  target_compile_definitions(${name} PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(${name} PRIVATE /W3 /utf-8 /EHsc /bigobj)
endfunction()

exeki_luau_target(exeki-luau-common ${LUAU_COMMON_SOURCES})
exeki_luau_target(exeki-luau-ast ${LUAU_AST_SOURCES})
target_link_libraries(exeki-luau-ast PUBLIC exeki-luau-common)
exeki_luau_target(exeki-luau-bytecode ${LUAU_BYTECODE_SOURCES})
target_link_libraries(exeki-luau-bytecode PUBLIC exeki-luau-common)
exeki_luau_target(exeki-luau-compiler ${LUAU_COMPILER_SOURCES})
target_link_libraries(exeki-luau-compiler PUBLIC exeki-luau-ast exeki-luau-bytecode exeki-luau-common)
exeki_luau_target(exeki-luau-vm ${LUAU_VM_SOURCES})
target_link_libraries(exeki-luau-vm PUBLIC exeki-luau-common exeki-luau-bytecode)

# ---------------------------------------------------------------------------
# Payload DLL
# ---------------------------------------------------------------------------
add_library(exeki-payload SHARED
  payload/bootstrap.cpp
  payload/main.cpp
  payload/luau_host.cpp
  payload/seh_getter.cpp
  payload/pipe.cpp
  payload/json.cpp
)

target_include_directories(exeki-payload PRIVATE ${EXEKI_INCLUDE_DIR})
target_link_libraries(exeki-payload PRIVATE
  exeki-luau-vm
  exeki-luau-compiler
  exeki-luau-ast
  exeki-luau-bytecode
  exeki-luau-common
)
target_compile_features(exeki-payload PRIVATE cxx_std_17)
target_compile_definitions(exeki-payload PRIVATE EXEKI_PAYLOAD_BUILD=1 NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(exeki-payload PRIVATE /W4 /permissive- /utf-8 /EHsc)
set_target_properties(exeki-payload PROPERTIES
  OUTPUT_NAME "exeki-payload"
  PREFIX ""
  SUFFIX ".dll"
)
# A fixed preferred base removes the need for relocation in the common case.
# The injector still applies relocations when the address is occupied.
target_link_options(exeki-payload PRIVATE
  /DYNAMICBASE:NO
  /HIGHENTROPYVA:NO
  /BASE:0x1E0000000
  /INCREMENTAL:NO
)
# The bootstrap runs before the C runtime exists. It must not reference the
# security cookie or unwind tables.
set_source_files_properties(payload/bootstrap.cpp PROPERTIES
  COMPILE_OPTIONS "/GS-;/EHs-c-"
)
# SEH-guarded getter TU: real __try/__except unwinding. Lifetimes in that
# TU are POD-only, so /EHs-c- (no C++ EH) is safe there and required —
# __try is rejected in /EHsc functions. A VEH abandon-frame hack cannot
# restore callee-saved registers clobbered by a faulting getter.
set_source_files_properties(payload/seh_getter.cpp PROPERTIES
  COMPILE_OPTIONS "/EHs-c-;/GS-"
)

# ---------------------------------------------------------------------------
# Injector core, CLI, and integration test
# ---------------------------------------------------------------------------
set(EXEKI_INJECTOR_SOURCES
  injector/pe.cpp
  injector/process.cpp
  injector/mapper.cpp
  injector/json.cpp
)

add_library(exeki-injector-core STATIC ${EXEKI_INJECTOR_SOURCES})
target_include_directories(exeki-injector-core PUBLIC ${EXEKI_INCLUDE_DIR})
target_compile_features(exeki-injector-core PUBLIC cxx_std_17)
target_compile_definitions(exeki-injector-core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(exeki-injector-core PUBLIC /W4 /permissive- /utf-8 /EHsc)
target_link_libraries(exeki-injector-core PUBLIC
  kernel32
  user32
  advapi32
  ntdll
)

add_executable(exeki-injector injector/main.cpp)
target_link_libraries(exeki-injector PRIVATE exeki-injector-core)
set_target_properties(exeki-injector PROPERTIES OUTPUT_NAME "exeki-injector")
target_link_options(exeki-injector PRIVATE /INCREMENTAL:NO)

add_executable(exeki-injection-test injector/test_main.cpp)
target_link_libraries(exeki-injection-test PRIVATE exeki-injector-core)
set_target_properties(exeki-injection-test PROPERTIES OUTPUT_NAME "exeki-injection-test")
target_link_options(exeki-injection-test PRIVATE /INCREMENTAL:NO)
add_dependencies(exeki-injection-test exeki-payload)

# Isolated vendored-VM test: sandbox proxy semantics + shadow-table copy
# pattern used for the client `task` table (no client process involved).
add_executable(exeki-sandbox-test tests/sandbox_proxy_test.cpp)
target_link_libraries(exeki-sandbox-test PRIVATE exeki-luau-vm)
set_target_properties(exeki-sandbox-test PROPERTIES OUTPUT_NAME "exeki-sandbox-test")
target_compile_options(exeki-sandbox-test PRIVATE /W4 /EHsc)
target_link_options(exeki-sandbox-test PRIVATE /INCREMENTAL:NO)

enable_testing()
add_test(NAME exeki-injection COMMAND $<TARGET_FILE:exeki-injection-test> $<TARGET_FILE:exeki-payload>)
set_tests_properties(exeki-injection PROPERTIES WORKING_DIRECTORY $<TARGET_FILE_DIR:exeki-payload>)
add_test(NAME exeki-sandbox-proxy COMMAND $<TARGET_FILE:exeki-sandbox-test>)
