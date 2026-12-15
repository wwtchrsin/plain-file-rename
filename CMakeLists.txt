cmake_minimum_required(VERSION 3.13)
project(plain_file_rename C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(PRX_BUILD_SHARED "Build plain-reg-ex as a shared library" OFF)

if(MSVC)
  add_compile_options(/W4 /utf-8)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -pedantic)
endif()

# ---- library -----------------------------------------------------------
set(PRX_SOURCES
  src/prx_util.c
  src/prx_parse.c
  src/prx_match.c
  src/prx_replace.c)

if(PRX_BUILD_SHARED)
  add_library(plainregex SHARED ${PRX_SOURCES})
  target_compile_definitions(plainregex PUBLIC PRX_SHARED PRIVATE PRX_BUILDING)
  if(NOT MSVC)
    set_target_properties(plainregex PROPERTIES C_VISIBILITY_PRESET hidden)
  endif()
else()
  add_library(plainregex STATIC ${PRX_SOURCES})
endif()
target_include_directories(plainregex PUBLIC include)

# ---- applications ------------------------------------------------------
add_executable(prx apps/prx_cli.c apps/platform.c)
target_link_libraries(prx PRIVATE plainregex)

add_executable(plain-rename apps/plain_rename.c apps/platform.c)
target_link_libraries(plain-rename PRIVATE plainregex)

if(WIN32)
  target_link_libraries(prx PRIVATE shell32)
  target_link_libraries(plain-rename PRIVATE shell32)
  # The matcher is recursive: give the programs a generous stack.
  if(MSVC)
    target_link_options(prx PRIVATE /STACK:8388608)
    target_link_options(plain-rename PRIVATE /STACK:8388608)
  else()
    target_link_options(prx PRIVATE -Wl,--stack,8388608)
    target_link_options(plain-rename PRIVATE -Wl,--stack,8388608)
  endif()
endif()

# ---- tests -------------------------------------------------------------
enable_testing()
add_executable(test_plain_regex tests/test_plain_regex.c)
target_link_libraries(test_plain_regex PRIVATE plainregex)
add_test(NAME plain_regex COMMAND test_plain_regex)
