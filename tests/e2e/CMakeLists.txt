if(TARGET roommate::server)
  add_executable(quic_probe quic_probe.cpp)
  target_link_libraries(quic_probe PRIVATE roommate::core roommate::server roommate::options)
endif()
if(TARGET roommate::client)
  add_executable(stream_probe stream_probe.cpp)
  target_link_libraries(stream_probe PRIVATE roommate::core roommate::client roommate::options)
  add_executable(quic_swap_probe quic_swap_probe.cpp)
  target_link_libraries(quic_swap_probe PRIVATE roommate::core roommate::client roommate::options)
endif()
if(TARGET roommate::manager)
  add_executable(manager_driver manager_driver.cpp)
  target_link_libraries(manager_driver PRIVATE roommate::manager roommate_tls)
endif()

# The internet around the suites. Linked only to libraries, never to Roommate's own code, which it judges.
if(ROOMMATE_LINUX)
  add_executable(net_helper net_helper/main.cpp net_helper/servers.cpp net_helper/clients.cpp
                            net_helper/capture.cpp net_helper/h3_get.cpp)
  target_link_libraries(net_helper PRIVATE roommate_quic roommate_tls roommate::options)
endif()

# The suites, for `sudo ctest -L e2e` (Linux, root: they create network namespaces). Run without
# root they report as skipped.
if(ROOMMATE_LINUX AND TARGET roommate::server AND TARGET roommate::client)
  set(roommate_e2e local:ws local:quic local:switch reality:ws split:ws setup:ws relay:ws ipv6:ws servers:ws servers:quic everything:ws everything:quic app:ws browser:ws)
  foreach(item IN LISTS roommate_e2e)
    string(REPLACE ":" ";" parts ${item})
    list(GET parts 0 suite)
    list(GET parts 1 transport)
    add_test(NAME e2e_${suite}_${transport}
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run.sh --suite ${suite} --transport ${transport} --build ${CMAKE_BINARY_DIR}
                     --report ${CMAKE_CURRENT_BINARY_DIR}/e2e-${suite}-${transport}.json)
    set_tests_properties(e2e_${suite}_${transport} PROPERTIES LABELS e2e RUN_SERIAL TRUE TIMEOUT 3600 SKIP_RETURN_CODE 77)
  endforeach()
endif()
