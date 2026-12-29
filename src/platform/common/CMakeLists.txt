add_library(roommate_platform_common state_file.cpp tunnel_routes.cpp)
add_library(roommate::platform_common ALIAS roommate_platform_common)
target_include_directories(roommate_platform_common PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_platform_common PUBLIC roommate::core PRIVATE roommate::options)
