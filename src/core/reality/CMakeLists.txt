add_library(roommate_core_reality
  hello.cpp
  reality.cpp
  fingerprint.cpp
)
add_library(roommate::core_reality ALIAS roommate_core_reality)
target_include_directories(roommate_core_reality PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_reality PUBLIC roommate::core_base PRIVATE roommate_tls roommate_brotli_dec roommate::options)
