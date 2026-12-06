cmake_minimum_required(VERSION 3.21)
project(exeki_luau_worker LANGUAGES C CXX)

include(FetchContent)
set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LUAU_EXTERN_C OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
  luau
  GIT_REPOSITORY https://github.com/luau-lang/luau.git
  GIT_TAG 0.748
  GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(luau)

add_executable(exeki-luau-worker src/main.cpp)
target_compile_features(exeki-luau-worker PRIVATE cxx_std_17)
target_link_libraries(exeki-luau-worker PRIVATE Luau.Compiler Luau.VM)
if(MSVC)
  target_compile_options(exeki-luau-worker PRIVATE /W4 /permissive-)
else()
  target_compile_options(exeki-luau-worker PRIVATE -Wall -Wextra -Wpedantic)
endif()
