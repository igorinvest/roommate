add_library(roommate_client_profile profile/profile.cpp profile/import_link.cpp)
add_library(roommate::client_profile ALIAS roommate_client_profile)
target_include_directories(roommate_client_profile PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_client_profile PUBLIC roommate::core roommate::log PRIVATE roommate::options roommate_toml)

if(NOT ROOMMATE_BUILD_CLIENT)
  return()
endif()

add_library(roommate_client
  client_core.cpp
  device.cpp
  close_reason.cpp
  dns/dns_relay.cpp
  streams/flow_bridge.cpp
  connection/keepalive.cpp
  connection/quic_path.cpp
  connection/transport_switch.cpp
  streams/stream_routing.cpp
  connection/ws_client.cpp
  dns/dns_intercept.cpp
  streams/stream_stack.cpp
  streams/lwip_callbacks.cpp
  servers/name_switch.cpp
  servers/order.cpp
  servers/several_servers.cpp
  servers/stand_ins.cpp
)
add_library(roommate::client ALIAS roommate_client)
target_include_directories(roommate_client PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_client PUBLIC roommate::core roommate::log roommate::client_profile PRIVATE roommate::options roommate_lwip)
