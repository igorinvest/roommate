# The client for apps whose system hands them the packets, behind a C interface (tunnel.h): Apple's Network
# Extension and Android's VpnService. For Apple, apps/Roommate Swift/Scripts/build-core.sh builds it and merges it
# with its dependencies into the one static library Xcode links.
add_library(roommate_platform_app STATIC tunnel.cpp)
add_library(roommate::platform_app ALIAS roommate_platform_app)
target_include_directories(roommate_platform_app PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(roommate_platform_app PUBLIC roommate::client PRIVATE roommate::options roommate_app_tunnel)
if(TARGET roommate::platform_macos)
  target_link_libraries(roommate_platform_app PRIVATE roommate::platform_macos)
elseif(ROOMMATE_APPLE)
  target_link_libraries(roommate_platform_app PRIVATE resolv)
endif()
