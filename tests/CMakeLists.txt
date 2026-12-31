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
  test_fill_oracle.cpp
  test_ghosts.cpp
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

# test_ghosts.cpp tests a header of the tools.
target_include_directories(bookreplay_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/tools)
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

# The tools are for a licensed corpus that is never in the tree, so nothing
# would run them. This writes a day a first-in-first-out venue could have
# published and holds each tool to passing on it, and to having had something
# to pass on: every tool says "proves nothing" of a run that checked nothing.
if(BOOKREPLAY_BUILD_TOOLS)
  add_executable(synthetic_day synthetic_day.cpp)
  target_include_directories(synthetic_day PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(synthetic_day PRIVATE bookreplay::bookreplay bookreplay::zstd)
  bookreplay_set_warnings(synthetic_day)

  set(BOOKREPLAY_DAY_DIR ${CMAKE_CURRENT_BINARY_DIR}/synthetic_day_files)
  set(BOOKREPLAY_BOOK_ARGS
    ${BOOKREPLAY_DAY_DIR}/day.mbo.dbn
    --definition ${BOOKREPLAY_DAY_DIR}/day.definition.dbn)
  set(BOOKREPLAY_CHECK_ARGS
    ${BOOKREPLAY_BOOK_ARGS} --status ${BOOKREPLAY_DAY_DIR}/day.status.dbn)
  set(BOOKREPLAY_FILL_ARGS ${BOOKREPLAY_CHECK_ARGS} --instrument 42004177)
  # Cut to fit a day under a minute long.
  set(BOOKREPLAY_PROGRAM_ARGS
    --protection-ticks 2 --horizon-s 2 --limit-every-s 1 --market-every-s 2)

  add_test(NAME tools.synthetic_day COMMAND synthetic_day ${BOOKREPLAY_DAY_DIR})
  add_test(NAME tools.book_check COMMAND book_check ${BOOKREPLAY_CHECK_ARGS})
  add_test(NAME tools.book_check_fast COMMAND book_check ${BOOKREPLAY_CHECK_ARGS} --book fast)
  add_test(NAME tools.book_oracle COMMAND book_oracle ${BOOKREPLAY_BOOK_ARGS})
  add_test(NAME tools.fill_shadow COMMAND fill_shadow ${BOOKREPLAY_FILL_ARGS})
  add_test(NAME tools.fill_shadow_fast COMMAND fill_shadow ${BOOKREPLAY_FILL_ARGS} --book fast)
  add_test(NAME tools.fill_oracle
    COMMAND fill_oracle ${BOOKREPLAY_FILL_ARGS} ${BOOKREPLAY_PROGRAM_ARGS})
  set(BOOKREPLAY_TOOL_TESTS
    tools.book_check tools.book_check_fast tools.book_oracle tools.fill_shadow
    tools.fill_shadow_fast tools.fill_oracle)

  set_tests_properties(tools.synthetic_day PROPERTIES FIXTURES_SETUP synthetic_day LABELS unit)
  set_tests_properties(${BOOKREPLAY_TOOL_TESTS} PROPERTIES LABELS unit)
  set_property(TEST ${BOOKREPLAY_TOOL_TESTS} APPEND PROPERTY FIXTURES_REQUIRED synthetic_day)
  set_property(TEST ${BOOKREPLAY_TOOL_TESTS} APPEND PROPERTY
    FAIL_REGULAR_EXPRESSION "proves nothing")
endif()
