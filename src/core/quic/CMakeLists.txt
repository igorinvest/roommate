add_library(roommate_core_quic
  tls.cpp
  initial.cpp
  conn.cpp
  callbacks.cpp
  h3.cpp
  streams.cpp
)
add_library(roommate::core_quic ALIAS roommate_core_quic)
target_include_directories(roommate_core_quic PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_quic PUBLIC roommate::core_tunnel roommate::core_io PRIVATE roommate_quic roommate::options)
