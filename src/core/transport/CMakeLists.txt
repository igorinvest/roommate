add_library(roommate_core_transport
  transport.cpp
)
add_library(roommate::core_transport ALIAS roommate_core_transport)
target_include_directories(roommate_core_transport PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_transport PUBLIC roommate::core_base PRIVATE roommate::options)
