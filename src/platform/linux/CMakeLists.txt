add_library(roommate_platform_linux_tun tun.cpp)
add_library(roommate::platform_linux_tun ALIAS roommate_platform_linux_tun)
target_include_directories(roommate_platform_linux_tun PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_platform_linux_tun PUBLIC roommate::core PRIVATE roommate::options)

if(TARGET roommate::server)
  add_library(roommate_platform_linux_server server_net.cpp)
  add_library(roommate::platform_linux_server ALIAS roommate_platform_linux_server)
  target_link_libraries(roommate_platform_linux_server PUBLIC roommate::platform_linux_tun roommate::server
                        PRIVATE roommate::options)
endif()

if(TARGET roommate::client)
  add_library(roommate_platform_linux_client client_net.cpp)
  add_library(roommate::platform_linux_client ALIAS roommate_platform_linux_client)
  target_link_libraries(roommate_platform_linux_client
    PUBLIC roommate::platform_common roommate::platform_linux_tun roommate::client
    PRIVATE roommate::options)
endif()
