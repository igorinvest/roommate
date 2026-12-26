add_library(roommate_server
  server_core.cpp
  packet_path.cpp
  counters.cpp
  settings.cpp
  stream_relay.cpp
  sessions/address_pool.cpp
  sessions/sessions.cpp
  sessions/logins.cpp
  sessions/relay_users.cpp
  sessions/transport_switch.cpp
  policy/access_rules.cpp
  policy/catalog_index.cpp
  policy/destination.cpp
  policy/routing.cpp
  dns/dns_proxy.cpp
  dns/fake_ip.cpp
  dns/resolver.cpp
  fronts/certificate_files.cpp
  fronts/h2_link.cpp
  fronts/listener_options.cpp
  fronts/quic_front.cpp
  fronts/quic_token.cpp
  fronts/reality_front.cpp
  fronts/reality_probe.cpp
  fronts/relay_front.cpp
  fronts/shared_port.cpp
  fronts/stranger_page.cpp
  fronts/websocket_front.cpp
)
add_library(roommate::server ALIAS roommate_server)
target_include_directories(roommate_server PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_server PUBLIC roommate::core roommate::log PRIVATE roommate_uws roommate::options)
