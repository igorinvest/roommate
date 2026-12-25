add_library(roommate_core_wire
  capsule.cpp
  proto.cpp
  auth.cpp
  packet.cpp
)
add_library(roommate::core_wire ALIAS roommate_core_wire)
target_include_directories(roommate_core_wire PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_wire PUBLIC roommate::core_base PRIVATE roommate_json roommate::options)
