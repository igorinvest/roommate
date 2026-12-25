# The events the server, the client and the programs log, their fields and levels, and the sink
# they log to. Header only; above core, which logs nothing itself.
add_library(roommate_log INTERFACE)
add_library(roommate::log ALIAS roommate_log)
target_include_directories(roommate_log INTERFACE ${PROJECT_SOURCE_DIR}/src)
