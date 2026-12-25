add_subdirectory(base)
add_subdirectory(wire)
add_subdirectory(dns)
add_subdirectory(transport)
add_subdirectory(io)
add_subdirectory(tunnel)
add_subdirectory(quic)
add_subdirectory(h2)
add_subdirectory(reality)

add_library(roommate_core INTERFACE)
add_library(roommate::core ALIAS roommate_core)
target_link_libraries(roommate_core INTERFACE
  roommate::core_base
  roommate::core_wire
  roommate::core_dns
  roommate::core_transport
  roommate::core_io
  roommate::core_tunnel
  roommate::core_quic
  roommate::core_h2
  roommate::core_reality
  roommate_uv
  roommate_tls
)
