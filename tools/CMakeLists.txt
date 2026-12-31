add_executable(dbn_dump dbn_dump.cpp)
target_link_libraries(dbn_dump PRIVATE bookreplay::bookreplay)
bookreplay_set_warnings(dbn_dump)

add_executable(replay_demo replay_demo.cpp)
target_link_libraries(replay_demo PRIVATE bookreplay::bookreplay)
bookreplay_set_warnings(replay_demo)

add_executable(book_check book_check.cpp)
target_link_libraries(book_check PRIVATE bookreplay::bookreplay)
bookreplay_set_warnings(book_check)

add_executable(book_diff book_diff.cpp)
target_link_libraries(book_diff PRIVATE bookreplay::bookreplay)
bookreplay_set_warnings(book_diff)

add_executable(book_oracle book_oracle.cpp)
target_link_libraries(book_oracle PRIVATE bookreplay::bookreplay)
bookreplay_set_warnings(book_oracle)

add_executable(fill_shadow fill_shadow.cpp)
target_link_libraries(fill_shadow PRIVATE bookreplay::bookreplay)
bookreplay_set_warnings(fill_shadow)

add_executable(fill_oracle fill_oracle.cpp)
target_link_libraries(fill_oracle PRIVATE bookreplay::bookreplay)
bookreplay_set_warnings(fill_oracle)
