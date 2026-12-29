cmake_minimum_required(VERSION 3.21...4.3)

project(Soldo LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug, RelWithDebInfo or Release" FORCE)
endif()

option(SOLDO_WALLETS "Build wallets, payment gate and miner" ON)
option(SOLDO_TESTS "Build tests" ON)
option(SOLDO_STATIC "Link the runtime and Boost statically" ${MSVC})
# "native" binaries do not start on older processors, so it is never the default.
set(SOLDO_ARCH "" CACHE STRING "GCC/Clang -march value, empty for a portable binary")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)


if(MSVC)
  if(SOLDO_STATIC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endif()
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN)
  # 4996, 4345: noise from the inherited code. utf-8: comments are not in the system code page.
  add_compile_options(/bigobj /MP /W3 /utf-8 /wd4996 /wd4345)
  # Deep recursion in the old wallet code needs more than the default 1 MB.
  add_link_options(/STACK:10485760)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -maes -msse4.1)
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

set(Boost_USE_STATIC_LIBS ${SOLDO_STATIC})
set(Boost_USE_STATIC_RUNTIME ${SOLDO_STATIC})
if(POLICY CMP0167)
  # The prebuilt Windows archive has no BoostConfig.cmake, only the old module finds it.
  cmake_policy(SET CMP0167 OLD)
endif()
set(Boost_NO_WARN_NEW_VERSIONS ON)
# Boost.System is header-only since 1.69 and has no library at all since 1.89.
find_package(Boost 1.74 REQUIRED COMPONENTS filesystem thread date_time chrono regex serialization program_options)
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
include_directories(SYSTEM ${Boost_INCLUDE_DIRS})

configure_file(src/version.h.in version/version.h)

add_subdirectory(external)
add_subdirectory(src)

if(SOLDO_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
