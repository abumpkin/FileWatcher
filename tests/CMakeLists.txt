add_executable(fwtests
  watcher_tests.cpp)
target_link_libraries(fwtests PRIVATE fw)

add_test(NAME watcher_bounded_wait COMMAND fwtests)
# 双保险：函数本身全是有界等待，但万一将来有人加了会阻塞的用例，这条兜住。
set_tests_properties(watcher_bounded_wait PROPERTIES TIMEOUT 30)

add_executable(fwfeature_tests
  file_users_etw_tests.cpp)
target_link_libraries(fwfeature_tests PRIVATE fw)

add_test(NAME file_users_and_etw_bounded COMMAND fwfeature_tests)
set_tests_properties(file_users_and_etw_bounded PROPERTIES TIMEOUT 30)

add_executable(fwmenu_tests
  shell_menu_tests.cpp)
target_link_libraries(fwmenu_tests PRIVATE fw)

add_test(NAME shell_menu_bounded COMMAND fwmenu_tests)
set_tests_properties(shell_menu_bounded PROPERTIES TIMEOUT 30)
