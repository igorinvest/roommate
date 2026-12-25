add_library(roommate_core_dns
  dns.cpp
)
add_library(roommate::core_dns ALIAS roommate_core_dns)
target_include_directories(roommate_core_dns PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_dns PUBLIC roommate::core_base PRIVATE roommate::options)
