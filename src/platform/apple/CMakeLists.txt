# The client for Apple's Network Extension, behind a C interface for Swift (tunnel.h).
# apps/Roommate Swift/Scripts/build-core.sh builds it and merges it with its dependencies into the
# one static library Xcode links.
add_library(roommate_platform_apple STATIC tunnel.cpp)
add_library(roommate::platform_apple ALIAS roommate_platform_apple)
target_include_directories(roommate_platform_apple PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_platform_apple PUBLIC roommate::client PRIVATE roommate::options roommate_app_tunnel)
if(TARGET roommate::platform_macos)
  target_link_libraries(roommate_platform_apple PRIVATE roommate::platform_macos)
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  target_link_libraries(roommate_platform_apple PRIVATE resolv)
endif()
