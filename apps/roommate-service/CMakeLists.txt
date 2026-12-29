# The background service of the app for Linux and Windows: it runs the tunnel, and the app (apps/Roommate Qt) tells it
# what to do.
if(ROOMMATE_WINDOWS)
  set(_system windows)
  set(_network roommate::platform_windows)
else()
  set(_system linux)
  set(_network roommate::platform_linux_client)
endif()
add_library(roommate_service_lib STATIC
  authority_${_system}.cpp
  control_socket.cpp
  controller.cpp
  daemon.cpp
  protocol.cpp
  saved_profile.cpp
  system_${_system}.cpp
  tunnel_run.cpp
)
target_include_directories(roommate_service_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(roommate_service_lib
  PUBLIC roommate_app_tunnel ${_network} roommate_uv
  PRIVATE roommate_json roommate_tls roommate::options)

add_executable(roommate-service main_${_system}.cpp)
target_link_libraries(roommate-service PRIVATE roommate_service_lib roommate::options)
if(ROOMMATE_WINDOWS)
  target_link_libraries(roommate_service_lib PRIVATE advapi32 mincore)
  target_link_libraries(roommate-service PRIVATE shell32 ole32 uuid)
  # In one file, without the compiler's libraries. `wmain` takes arguments in any language.
  target_link_options(roommate-service PRIVATE -municode -static)
  install(TARGETS roommate-service RUNTIME DESTINATION . COMPONENT app)
else()
  install(TARGETS roommate-service RUNTIME DESTINATION libexec COMPONENT app)
endif()
