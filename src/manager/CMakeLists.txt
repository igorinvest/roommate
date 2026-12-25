# The server manager: the operator's servers, managed over SSH by running roommated's commands.
# The app talks to it through manager.h; it decides, the app shows.
add_library(roommate_manager STATIC manager.cpp ssh.cpp keys.cpp roommated.cpp c_api.cpp)
add_library(roommate::manager ALIAS roommate_manager)
target_include_directories(roommate_manager PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_manager PUBLIC roommate::admin PRIVATE roommate::core_base roommate_ssh2 roommate::options)
