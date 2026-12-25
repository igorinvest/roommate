# roommated's interface for programs: the JSON its commands print (json.hpp) and how command lines
# and names are written (words.hpp). roommated and the server manager (src/manager) both use it.
add_library(roommate_admin STATIC words.cpp)
add_library(roommate::admin ALIAS roommate_admin)
target_include_directories(roommate_admin PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_admin PUBLIC roommate_json PRIVATE roommate::options)
