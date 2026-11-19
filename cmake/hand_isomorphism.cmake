# Kevin Waugh's hand-isomorphism indexer (BSD-style license, see THIRD_PARTY_NOTICES.md),
# pinned by commit and checksum.
include(FetchContent)
FetchContent_Declare(hand_isomorphism_src
  URL https://github.com/kdub0/hand-isomorphism/archive/dabcee4a84c1d62ee6ded9b6ff02ece6823fcc0f.tar.gz
  URL_HASH SHA256=982adb9362076d1b708fc84e4effc05fa34f1d3c54ada2c9078d365d3f4a043f
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(hand_isomorphism_src)

add_library(hand_isomorphism STATIC
  ${hand_isomorphism_src_SOURCE_DIR}/src/hand_index.c
  ${hand_isomorphism_src_SOURCE_DIR}/src/deck.c)
target_include_directories(hand_isomorphism PUBLIC ${hand_isomorphism_src_SOURCE_DIR}/src)
set_target_properties(hand_isomorphism PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)
target_compile_options(hand_isomorphism PRIVATE -w)
target_link_libraries(hand_isomorphism PRIVATE m)
