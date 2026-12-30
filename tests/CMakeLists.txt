include(FetchContent)

FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.17.0
  GIT_SHALLOW    TRUE
  SYSTEM                     # keep our -Werror off GoogleTest's headers
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)  # match MSVC's /MD default
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

add_executable(bookreplay_tests
  test_book.cpp
  test_book_oracle.cpp
  test_dbn_layout.cpp
  test_dbn_reader.cpp
  test_dbn_roundtrip.cpp
  test_definition.cpp
  test_fast_book.cpp
  test_invariants.cpp
  test_mbo_source.cpp
  test_mbp10_diff.cpp
  test_naked_window.cpp
  test_order.cpp
  test_queue_positions.cpp
  test_queue_replay.cpp
  test_replay.cpp
  test_replay_invariants.cpp
  test_session_gate.cpp
  test_shadow_validation.cpp
  test_trade_source.cpp
)

target_include_directories(bookreplay_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# The encoder compresses, so the tests link zstd directly rather than through
# the library, which only ever decompresses.
target_link_libraries(bookreplay_tests PRIVATE bookreplay::bookreplay bookreplay::zstd GTest::gtest_main)
target_compile_definitions(bookreplay_tests PRIVATE
  BOOKREPLAY_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
)
bookreplay_set_warnings(bookreplay_tests)
# The typed tests instantiate the engine and the validation once for each book
# and each planted kernel. MSVC puts every instantiated function in a section
# of its own and its default object format stops at 65,279 of them (C1128).
# Not seen to fail: this lifts the limit rather than find out where it is.
target_compile_options(bookreplay_tests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)

# Counting allocations replaces operator new for the whole binary, which would
# hide a mismatched new and delete from ASan in every other test.
add_executable(bookreplay_allocation_tests
  test_fast_book_allocation.cpp
  counting_new.cpp
)
target_include_directories(bookreplay_allocation_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(bookreplay_allocation_tests PRIVATE
  bookreplay::bookreplay bookreplay::zstd GTest::gtest_main
)
bookreplay_set_warnings(bookreplay_allocation_tests)

include(GoogleTest)
gtest_discover_tests(bookreplay_tests
  PROPERTIES LABELS unit
  DISCOVERY_TIMEOUT 60
)
gtest_discover_tests(bookreplay_allocation_tests
  PROPERTIES LABELS unit
  DISCOVERY_TIMEOUT 60
)
