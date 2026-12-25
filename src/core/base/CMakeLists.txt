add_library(roommate_core_base
  net.cpp
  varint.cpp
  base64.cpp
  text.cpp
  crypto.cpp
  pin.cpp
  ranges.cpp
)
add_library(roommate::core_base ALIAS roommate_core_base)
target_include_directories(roommate_core_base PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_base PRIVATE roommate_tls roommate::options)
