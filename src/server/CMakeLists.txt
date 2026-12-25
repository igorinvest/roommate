add_library(roommate_server
  server.cpp
  policy/catalog_index.cpp
  dns/dns_proxy.cpp
  fronts/websocket_front.cpp
  login.cpp
  fronts/reality_front.cpp
  fronts/h2_link.cpp
  fronts/reality_probe.cpp
  fronts/quic_front.cpp
  dns/fake_ip.cpp
  fronts/quic_token.cpp
  policy/destination.cpp
  stream_relay.cpp
)
add_library(roommate::server ALIAS roommate_server)
target_include_directories(roommate_server PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_server PUBLIC roommate::core roommate::log PRIVATE roommate_uws roommate::options)
