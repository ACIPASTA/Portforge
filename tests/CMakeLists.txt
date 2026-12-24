# Every program is one source file plus the harness; ctest runs them all.
function(pf_test_program name)
  add_executable(${name} ${name}.c test_main.c ${ARGN})
  target_link_libraries(${name} PRIVATE pf_core)
  if(PF_ENABLE_TLS)
    target_link_libraries(${name} PRIVATE pf_mbedtls)
  endif()
  pf_harden(${name})
endfunction()

pf_test_program(unit)
target_compile_definitions(unit PRIVATE PF_TEST_EXAMPLE="${PROJECT_SOURCE_DIR}/config/portforge.ini.example")
pf_test_program(fuzz)
pf_test_program(server_test web.c)
pf_test_program(app_test web.c)

# One helper under the names of the programs it stands in for.
add_executable(fake_tool fake_tool.c)
target_link_libraries(fake_tool PRIVATE pf_core)
pf_harden(fake_tool)
set(fakes "${CMAKE_CURRENT_BINARY_DIR}/fakes")
set(copies "")
foreach(path IN ITEMS
    php/php-cgi java/bin/java db/bin/mariadbd db/bin/mariadb db/bin/mariadb-dump db/bin/mariadb-admin
    db/bin/mariadb-check db/bin/mariadb-install-db db/bin/aria_chk)
  list(APPEND copies COMMAND "${CMAKE_COMMAND}" -E copy_if_different
       "$<TARGET_FILE:fake_tool>" "${fakes}/${path}${CMAKE_EXECUTABLE_SUFFIX}")
endforeach()
add_custom_command(TARGET fake_tool POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${fakes}/php" "${fakes}/java/bin" "${fakes}/db/bin"
  ${copies} VERBATIM)
add_dependencies(app_test fake_tool portforge)
target_compile_definitions(app_test PRIVATE
  PF_TEST_FAKES="${fakes}" PF_TEST_CORE="$<TARGET_FILE:portforge>")

foreach(name IN ITEMS unit fuzz server_test app_test)
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES TIMEOUT 600)
endforeach()
