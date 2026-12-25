add_library(roommate_core_h2
  h2.cpp
  callbacks.cpp
  streams.cpp
)
add_library(roommate::core_h2 ALIAS roommate_core_h2)
target_include_directories(roommate_core_h2 PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_h2 PUBLIC roommate::core_base roommate::core_io PRIVATE roommate_h2 roommate::options)
