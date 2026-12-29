set(UPNPC_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(UPNPC_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(UPNPC_BUILD_TESTS OFF CACHE BOOL "" FORCE)

add_subdirectory(miniupnpc EXCLUDE_FROM_ALL)
add_subdirectory(argon2 EXCLUDE_FROM_ALL)
add_subdirectory(leveldb EXCLUDE_FROM_ALL)

set_property(TARGET upnpc-static argon2-static PROPERTY FOLDER external)
if(MSVC)
  target_compile_options(upnpc-static PRIVATE /wd4244 /wd4267)
else()
  target_compile_options(upnpc-static PRIVATE -Wno-unused-result -Wno-unused-value)
endif()
