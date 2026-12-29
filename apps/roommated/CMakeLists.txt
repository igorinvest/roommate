add_library(roommated_lib STATIC
            config/config.cpp config/config_files.cpp config/config_text.cpp config/toml_edit.cpp config/edit_lock.cpp config/ranges.cpp config/community_lists.cpp
            service/control.cpp service/usage.cpp service/log.cpp
            machine/ports.cpp machine/certificate.cpp machine/web_server.cpp machine/cover_check.cpp machine/relay.cpp machine/machine.cpp machine/site_finder.cpp
            commands/config_cli.cpp commands/users_cli.cpp commands/catalog_edit.cpp commands/catalog_cli.cpp commands/catalog_refresh.cpp commands/https_get.cpp commands/status.cpp commands/selftest.cpp commands/setup.cpp commands/remote.cpp commands/json_out.cpp)
get_filename_component(catalog_file "${ROOMMATE_CATALOG}" ABSOLUTE BASE_DIR ${PROJECT_SOURCE_DIR})
set(server_file ${PROJECT_SOURCE_DIR}/config/server.toml)
set(users_file ${PROJECT_SOURCE_DIR}/config/users.toml)
foreach(name IN ITEMS server users catalog)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${${name}_file})
  string(TOUPPER ${name} upper)
  file(READ ${${name}_file} ROOMMATE_${upper}_TEMPLATE)
endforeach()
configure_file(templates.hpp.in ${CMAKE_CURRENT_BINARY_DIR}/templates.hpp @ONLY)
target_include_directories(roommated_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(roommated_lib PUBLIC roommate::admin roommate_app_common roommate::client_profile roommate::server roommate::platform_linux_server roommate_toml roommate_json roommate_tls roommate::options)
add_executable(roommated main.cpp)
target_link_libraries(roommated PRIVATE roommated_lib)
install(TARGETS roommated RUNTIME DESTINATION sbin COMPONENT server)
