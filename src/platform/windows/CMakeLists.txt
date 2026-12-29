add_library(roommate_platform_windows adapter.cpp client_net.cpp dns_policy.cpp traffic_block.cpp)
add_library(roommate::platform_windows ALIAS roommate_platform_windows)
target_include_directories(roommate_platform_windows PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_platform_windows
  PUBLIC roommate::platform_common roommate::client
  PRIVATE iphlpapi fwpuclnt advapi32 ole32 ws2_32 roommate::options)
