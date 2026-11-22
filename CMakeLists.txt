cmake_minimum_required(VERSION 3.20)
project(hlua C)
set(CMAKE_C_STANDARD 99)
enable_testing()

file(GLOB LUA_SRCS CONFIGURE_DEPENDS src/*.c)
list(REMOVE_ITEM LUA_SRCS ${CMAKE_SOURCE_DIR}/src/lua.c ${CMAKE_SOURCE_DIR}/src/luac.c)

# Upstream src/Makefile does this per OS; luaconf.h only auto-detects Windows.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(LUA_USE_LINUX)
elseif(APPLE)
  add_compile_definitions(LUA_USE_MACOSX)
endif()

if(APPLE AND NOT CMAKE_OSX_ARCHITECTURES)
  set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")  # universal dylib
endif()

add_library(lua_objs OBJECT ${LUA_SRCS})
set_target_properties(lua_objs PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(lua_objs PUBLIC src)

add_library(lua_core STATIC $<TARGET_OBJECTS:lua_objs>)
target_include_directories(lua_core PUBLIC src)

add_executable(lua src/lua.c)
target_link_libraries(lua lua_core)
if(APPLE)
  target_link_libraries(lua readline)  # lua.c uses readline on macOS, like src/Makefile
endif()
add_executable(luac src/luac.c)
target_link_libraries(luac lua_core)
if(NOT WIN32)
  target_link_libraries(lua_core PUBLIC m ${CMAKE_DL_LIBS})
endif()

set(TEST_LIB lua_core)
file(GLOB HLUA_SRCS CONFIGURE_DEPENDS hlua/*.c)
if(HLUA_SRCS)
  add_library(hlua_static STATIC ${HLUA_SRCS} $<TARGET_OBJECTS:lua_objs>)
  target_include_directories(hlua_static PUBLIC src hlua)
  # Shared lib recompiles Lua with LUA_BUILD_AS_DLL so Lua API symbols are exported too.
  add_library(hlua SHARED ${HLUA_SRCS} ${LUA_SRCS})
  target_include_directories(hlua PUBLIC src hlua)
  if(NOT WIN32)
    target_link_libraries(hlua_static PUBLIC m ${CMAKE_DL_LIBS})
    target_link_libraries(hlua PUBLIC m ${CMAKE_DL_LIBS})
  endif()
  target_compile_definitions(hlua PRIVATE HLUA_BUILD_DLL)
  if(WIN32)
    target_compile_definitions(hlua PRIVATE LUA_BUILD_AS_DLL)  # __declspec; ELF/Mach-O export by default
  endif()
  set_source_files_properties(${HLUA_SRCS} PROPERTIES COMPILE_DEFINITIONS LUA_LIB)
  set(TEST_LIB hlua_static)
endif()

file(GLOB TEST_SRCS CONFIGURE_DEPENDS tests/test_*.c)
foreach(t ${TEST_SRCS})
  get_filename_component(name ${t} NAME_WE)
  add_executable(${name} ${t})
  target_include_directories(${name} PRIVATE src hlua tests)
  target_link_libraries(${name} ${TEST_LIB})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES TIMEOUT 60)
endforeach()
target_compile_definitions(test_hlua_sandbox PRIVATE HLUA_SANDBOX_DIR="${CMAKE_SOURCE_DIR}/tests/sandbox")
set_tests_properties(test_hlua_sandbox PROPERTIES TIMEOUT 300)

# Script test runner and its self-test (good passes, bad must fail on both the assert and the step limit)
if(HLUA_SRCS)
  add_executable(hlua_test tools/hlua_test.c)
  target_include_directories(hlua_test PRIVATE src hlua)
  target_link_libraries(hlua_test hlua_static)
  set(ST ${CMAKE_SOURCE_DIR}/tests/scripts_selftest)
  add_test(NAME hlua_test_pass COMMAND hlua_test ${ST}/good.lua)
  add_test(NAME hlua_test_fail COMMAND hlua_test ${ST}/bad.lua)
  set_tests_properties(hlua_test_fail PROPERTIES WILL_FAIL TRUE)
  add_test(NAME hlua_test_fail_output COMMAND hlua_test ${ST}/bad.lua)
  set_tests_properties(hlua_test_fail_output PROPERTIES PASS_REGULAR_EXPRESSION
    "FAIL bad.test_assert: [^\n]*boom.*PASS bad.test_fine.*FAIL bad.test_loop: [^\n]*step limit.*1 passed, 2 failed")
  set_tests_properties(hlua_test_pass hlua_test_fail hlua_test_fail_output PROPERTIES TIMEOUT 60)
endif()

# The doc's first C block is the quick-start; compile and run it so it can't rot.
set(HLUA_DOC ${CMAKE_SOURCE_DIR}/doc/hlua.md)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${HLUA_DOC})
file(READ ${HLUA_DOC} HLUA_DOC_TEXT)
if(NOT HLUA_DOC_TEXT MATCHES "```c\n([^`]*)```")
  message(FATAL_ERROR "no c code block found in doc/hlua.md")
endif()
file(WRITE ${CMAKE_BINARY_DIR}/quickstart.c "${CMAKE_MATCH_1}")
if(HLUA_SRCS)
  add_executable(quickstart ${CMAKE_BINARY_DIR}/quickstart.c)
  target_include_directories(quickstart PRIVATE src hlua)
  target_link_libraries(quickstart ${TEST_LIB})
  add_test(NAME quickstart COMMAND quickstart)
  add_test(NAME docs_install COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR} -P ${CMAKE_SOURCE_DIR}/tests/docs_install/check.cmake)
  set_tests_properties(quickstart PROPERTIES TIMEOUT 60)
endif()

option(HLUA_LUA_TESTS "Download and run Lua's official test suite against the modified core" OFF)
if(HLUA_LUA_TESTS)
  include(tests/lua-tests/fetch.cmake)
  add_test(NAME lua_testsuite COMMAND lua -e_U=true all.lua WORKING_DIRECTORY ${LUA_TESTS_DIR})
  set_tests_properties(lua_testsuite PROPERTIES TIMEOUT 1800 PASS_REGULAR_EXPRESSION "final OK")
endif()

find_program(CARGO cargo)
if(CARGO AND HLUA_SRCS)
  add_test(NAME rust_hlua COMMAND ${CARGO} test --manifest-path ${CMAKE_SOURCE_DIR}/bindings/rust/hlua/Cargo.toml)
  set_tests_properties(rust_hlua PROPERTIES TIMEOUT 600
    ENVIRONMENT "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/rust_hlua_target")
endif()

find_program(DOTNET dotnet)
if(DOTNET AND HLUA_SRCS)
  foreach(tfm net8 net10)
    add_test(NAME dotnet_sandbox_${tfm} COMMAND ${DOTNET} run --project ${CMAKE_SOURCE_DIR}/tests/dotnet_sandbox -f ${tfm}.0 -p:HluaNative=$<TARGET_FILE:hlua>)
    set_tests_properties(dotnet_sandbox_${tfm} PROPERTIES TIMEOUT 300)
    add_test(NAME dotnet_hlua_${tfm} COMMAND ${DOTNET} run --project ${CMAKE_SOURCE_DIR}/tests/dotnet_hlua -f ${tfm}.0 -p:HluaNative=$<TARGET_FILE:hlua>)
    set_tests_properties(dotnet_hlua_${tfm} PROPERTIES TIMEOUT 300)
  endforeach()
  add_test(NAME dotnet_package COMMAND ${CMAKE_COMMAND} -DDOTNET=${DOTNET} -DNATIVE=$<TARGET_FILE:hlua> -DSRC=${CMAKE_SOURCE_DIR}
    -DWORK=${CMAKE_BINARY_DIR}/dotnet_package -P ${CMAKE_SOURCE_DIR}/tests/dotnet_package/run.cmake)
  set_tests_properties(dotnet_package PROPERTIES TIMEOUT 600)
endif()

# Unity package: copy the C# sources and this build's native library into bindings/unity/com.hlua (not part of ALL)
if(HLUA_SRCS)
  set(HLUA_UNITY_RUNTIME ${CMAKE_SOURCE_DIR}/bindings/unity/com.hlua/Runtime)
  file(GLOB HLUA_DOTNET_CS ${CMAKE_SOURCE_DIR}/bindings/dotnet/Hlua/*.cs)
  if(APPLE)
    set(HLUA_UNITY_ARCH macOS)
  else()
    set(HLUA_UNITY_ARCH x86_64)
  endif()
  set(HLUA_UNITY_PLUGINS ${HLUA_UNITY_RUNTIME}/Plugins/${HLUA_UNITY_ARCH})
  add_custom_target(unity_package
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HLUA_DOTNET_CS} ${HLUA_UNITY_RUNTIME}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${HLUA_UNITY_PLUGINS}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:hlua> ${HLUA_UNITY_PLUGINS}
    # the import settings: Unity deletes a .meta whose file is missing, so they live in Plugins~ (ignored by Unity)
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/bindings/unity/com.hlua/Plugins~/${HLUA_UNITY_ARCH}/$<TARGET_FILE_NAME:hlua>.meta ${HLUA_UNITY_PLUGINS}
    DEPENDS hlua)
  add_test(NAME unity_tgz COMMAND ${CMAKE_COMMAND} -DNATIVE=$<TARGET_FILE:hlua> -DSRC=${CMAKE_SOURCE_DIR}
    -DWORK=${CMAKE_BINARY_DIR}/unity_tgz -P ${CMAKE_SOURCE_DIR}/tests/unity_tgz/check.cmake)
  set_tests_properties(unity_tgz PROPERTIES TIMEOUT 120)
endif()
