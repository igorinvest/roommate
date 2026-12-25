add_library(roommate_platform_macos
  utun.cpp
  route.cpp
  dns.cpp
  client_net.cpp
)
add_library(roommate::platform_macos ALIAS roommate_platform_macos)
target_include_directories(roommate_platform_macos PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_platform_macos
  PUBLIC roommate::platform_common roommate::core roommate::client
  PRIVATE roommate::options "-framework SystemConfiguration" "-framework CoreFoundation")
