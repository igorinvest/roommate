add_library(roommate_core_tunnel
  shaping.cpp
  tunnel.cpp
)
add_library(roommate::core_tunnel ALIAS roommate_core_tunnel)
target_include_directories(roommate_core_tunnel PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_tunnel PUBLIC roommate::core_wire roommate::core_io PRIVATE roommate::options)
