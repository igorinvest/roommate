# The server manager: the operator's servers, managed over SSH by running roommated's commands.
# The app talks to it through manager.h; it decides, the app shows.
add_library(roommate_manager STATIC
  manager.cpp
  manager_core.cpp
  answers.cpp
  connections.cpp
  keys.cpp
  roommated.cpp
  server_list.cpp
  server_view.cpp
  ssh.cpp
  c_api.cpp
  requests/access_requests.cpp
  requests/new_server.cpp
  requests/server_requests.cpp
  requests/setting_requests.cpp
  requests/user_requests.cpp
)
add_library(roommate::manager ALIAS roommate_manager)
target_include_directories(roommate_manager PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_manager PUBLIC roommate::admin PRIVATE roommate::core_base roommate_ssh2 roommate::options)
