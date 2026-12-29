add_library(roommate_core_io
  loop.cpp
  address.cpp
  udp.cpp
  tcp.cpp
  poll.cpp
  socket.cpp
)
add_library(roommate::core_io ALIAS roommate_core_io)
target_include_directories(roommate_core_io PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_core_io PUBLIC roommate::core_base roommate_uv PRIVATE roommate::options)
