# Every check_*.cpp is one program and one ctest entry.
file(GLOB checks CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/check_*.cpp")
foreach(source IN LISTS checks)
  get_filename_component(name ${source} NAME_WE)
  add_executable(${name} ${source} check.h)
  target_link_libraries(${name} PRIVATE CryptoNoteCore P2P Rpc)
  set_target_properties(${name} PROPERTIES FOLDER tests)
  add_test(NAME ${name} COMMAND ${name})
  list(APPEND names ${name})
endforeach()
add_custom_target(checks DEPENDS ${names})

# The replay needs a real chain, so it is built with the checks but started by hand: see replay/main.cpp.
file(GLOB replay_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/replay/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/replay/*.h")
add_executable(replay ${replay_sources})
target_link_libraries(replay PRIVATE CryptoNoteCore P2P Rpc)
set_target_properties(replay PROPERTIES FOLDER tests)
