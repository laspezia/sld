cmake_minimum_required(VERSION 3.21...4.3)

project(Soldo LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug, RelWithDebInfo or Release" FORCE)
endif()

option(SOLDO_WALLETS "Build wallets, payment gate and miner" ON)
option(SOLDO_TESTS "Build tests" ON)
option(SOLDO_STATIC "Link the runtime statically" ${MSVC})
# "native" binaries do not start on older processors, so it is never the default.
set(SOLDO_ARCH "" CACHE STRING "GCC/Clang -march value, empty for a portable binary")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_C_STANDARD 11)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)


if(MSVC)
  if(SOLDO_STATIC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endif()
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN)
  # 4996, 4345: noise from the inherited code. utf-8: comments are not in the system code page.
  add_compile_options(/bigobj /MP /W3 /utf-8 /wd4996 /wd4345)
  # The symbols lie next to the programs: without them a crash says nothing.
  add_compile_options(/Z7)
  add_link_options(/DEBUG /OPT:REF /OPT:ICF "/PDBALTPATH:$<TARGET_PDB_FILE_NAME:$<TARGET_PROPERTY:NAME>>")
  # Deep recursion in the old wallet code needs more than the default 1 MB.
  add_link_options(/STACK:10485760)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -maes -msse4.1)
  # What is given to people should not tell where it was built
  add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=")
  if(SOLDO_ARCH)
    add_compile_options(-march=${SOLDO_ARCH})
  endif()
  if(NOT APPLE)
    add_compile_definitions(_GNU_SOURCE)
  endif()
  if(SOLDO_STATIC AND NOT APPLE)
    add_link_options(-static-libgcc -static-libstdc++)
  endif()
endif()

if(WIN32)
  set(SOLDO_PLATFORM Windows)
  set(SOLDO_SYSTEM Platform/Windows/system)
elseif(APPLE)
  set(SOLDO_PLATFORM Osx)
  set(SOLDO_SYSTEM Platform/Osx/system)
else()
  set(SOLDO_PLATFORM Linux)
  set(SOLDO_SYSTEM Platform/Linux/System)
endif()

find_package(Threads REQUIRED)

if(NOT WIN32)
  list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
  find_package(Readline)
  if(READLINE_FOUND)
    add_compile_definitions(HAVE_READLINE)
    include_directories(${Readline_INCLUDE_DIR})
    link_libraries(${Readline_LIBRARY})
  endif()
endif()

include_directories(
  include
  src
  external
  external/argon2/include
  "${CMAKE_BINARY_DIR}/version"
  "src/Platform/${SOLDO_PLATFORM}")
if(MSVC)
  include_directories(SYSTEM src/Platform/msc)
endif()

configure_file(src/version.h.in version/version.h)

add_subdirectory(external)
add_subdirectory(src)

if(SOLDO_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
