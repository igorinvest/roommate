add_library(roommate_app_common STATIC fs.cpp messages.cpp app_error.cpp)
if(NOT ROOMMATE_WINDOWS)  # for the server and its commands
  target_sources(roommate_app_common PRIVATE proc.cpp procnet.cpp net_client.cpp)
endif()
target_include_directories(roommate_app_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(roommate_app_common PUBLIC roommate::core_base roommate::log PRIVATE roommate_tls roommate::options)

# What the apps that run the client share: the Apple extension and the Linux service.
if(TARGET roommate::client)
  add_library(roommate_app_tunnel STATIC tunnel_setup.cpp kept_lists.cpp)
  target_link_libraries(roommate_app_tunnel PUBLIC roommate_app_common roommate::client PRIVATE roommate::options)
endif()
