# Linux programs from any system: cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/zig-linux.cmake -DZIG=C:/zig/zig.exe
# Zig is a compiler of C and C++ with the libraries of every system inside, https://ziglang.org
set(ZIG "zig" CACHE FILEPATH "The Zig compiler")
set(ZIG_TARGET "x86_64-linux-gnu.2.28" CACHE STRING "Processor, system and the oldest glibc the programs start with")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES ZIG ZIG_TARGET)

set(CMAKE_SYSTEM_NAME Linux)
string(REGEX MATCH "^[^-]+" CMAKE_SYSTEM_PROCESSOR "${ZIG_TARGET}")
set(CMAKE_C_COMPILER "${ZIG}" cc -target ${ZIG_TARGET})
set(CMAKE_CXX_COMPILER "${ZIG}" c++ -target ${ZIG_TARGET})

# CMake wants a program without arguments here
foreach(tool ar ranlib)
  string(TOUPPER ${tool} variable)
  if(CMAKE_HOST_WIN32)
    set(wrapper "${CMAKE_BINARY_DIR}/zig-${tool}.cmd")
    file(WRITE "${wrapper}" "@\"${ZIG}\" ${tool} %*\r\n")
  else()
    set(wrapper "${CMAKE_BINARY_DIR}/zig-${tool}")
    file(WRITE "${wrapper}" "#!/bin/sh\nexec \"${ZIG}\" ${tool} \"$@\"\n")
    file(CHMOD "${wrapper}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
  endif()
  set(CMAKE_${variable} "${wrapper}" CACHE FILEPATH "" FORCE)
endforeach()

# Names of functions make a program five times bigger. For them there is -DCMAKE_BUILD_TYPE=RelWithDebInfo
set(CMAKE_EXE_LINKER_FLAGS_RELEASE_INIT "-s")

set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
