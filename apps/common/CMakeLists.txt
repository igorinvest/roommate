add_library(roommate_app_common STATIC fs.cpp proc.cpp procnet.cpp net_client.cpp messages.cpp app_error.cpp)
target_include_directories(roommate_app_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(roommate_app_common PUBLIC roommate::core_base roommate::log PRIVATE roommate_tls roommate::options)
