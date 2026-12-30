# Every check_*.cpp is one program and one ctest entry.
file(GLOB checks CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/check_*.cpp")
if(NOT SOLDO_WALLETS)
  list(FILTER checks EXCLUDE REGEX "check_(wallet|money)")
endif()
foreach(source IN LISTS checks)
  get_filename_component(name ${source} NAME_WE)
  add_executable(${name} ${source} check.h check_log.h check_node.h check_coins.h check_root.h)
  target_link_libraries(${name} PRIVATE CryptoNoteCore P2P Rpc leveldb)
  if(name MATCHES "check_(wallet|money)")
    target_link_libraries(${name} PRIVATE WalletRpc Wallet InProcessNode HardwareKey Mnemonics)
  endif()
  set_target_properties(${name} PROPERTIES FOLDER tests)
  add_test(NAME ${name} COMMAND ${name})
  list(APPEND names ${name})
endforeach()
add_custom_target(checks DEPENDS ${names})

# For tools/wallet.ps1
add_executable(make_chain make_chain.cpp)
target_link_libraries(make_chain PRIVATE CryptoNoteCore P2P Rpc)
set_target_properties(make_chain PROPERTIES FOLDER tests)

# The replay needs a real chain, so it is built with the checks but started by hand: see replay/main.cpp.
file(GLOB replay_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/replay/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/replay/*.h")
add_executable(replay ${replay_sources})
target_link_libraries(replay PRIVATE CryptoNoteCore P2P Rpc)
set_target_properties(replay PROPERTIES FOLDER tests)
