cmake_minimum_required(VERSION 3.28)

project(roommate LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
add_compile_options("$<$<NOT:$<COMPILE_LANGUAGE:ASM_NASM>>:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.;-ffile-prefix-map=${CMAKE_BINARY_DIR}=build>")

option(ROOMMATE_BUILD_SERVER "Build the server library and roommated" ON)
option(ROOMMATE_BUILD_CLIENT "Build the client library" ON)
option(ROOMMATE_BUILD_CLI "Build the roommate client" ON)
option(ROOMMATE_BUILD_APP_SERVICE "Build the background service of the app for Linux and Windows" ON)
option(ROOMMATE_BUILD_APP "Build the app for Linux or Windows (needs Qt 6.8 or later) and its package" OFF)
option(ROOMMATE_BUILD_TESTS "Build unit and end-to-end tests (on in the debug preset)" OFF)
option(ROOMMATE_BUILD_FUZZ "Build fuzz targets (Clang with libFuzzer)" OFF)
option(ROOMMATE_WERROR "Treat warnings in our code as errors" ON)
option(ROOMMATE_BUILD_MANAGER "Build the server manager library (the app manages servers over SSH)" ON)
option(ROOMMATE_BUILD_APP_TUNNEL "Build the client library for the apps for macOS, iOS and Android" OFF)
set(ROOMMATE_CATALOG config/catalog.toml CACHE STRING
    "The services a new server lists; config/catalog-empty.toml: none (a relative path starts at the source folder)")
option(ROOMMATE_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(ROOMMATE_LINUX ON)
elseif(APPLE)
  set(ROOMMATE_APPLE ON)
elseif(WIN32)
  set(ROOMMATE_WINDOWS ON)
  # Windows 10 or later, and headers without the parts that get in the way.
  add_compile_definitions(_WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006 UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

if(NOT ROOMMATE_LINUX)
  set(ROOMMATE_BUILD_SERVER OFF CACHE BOOL "" FORCE)
endif()
if(ROOMMATE_WINDOWS)
  set(ROOMMATE_BUILD_MANAGER OFF CACHE BOOL "" FORCE)
endif()

include(cmake/Options.cmake)
include(cmake/Deps.cmake)

function(roommate_add dir)
  if(EXISTS ${CMAKE_SOURCE_DIR}/${dir}/CMakeLists.txt)
    add_subdirectory(${dir})
  endif()
endfunction()

roommate_add(src/core)
roommate_add(src/log)

if(ROOMMATE_BUILD_SERVER OR ROOMMATE_BUILD_MANAGER)
  roommate_add(src/admin)
endif()

if(ROOMMATE_BUILD_SERVER)
  roommate_add(src/server)
endif()

if(ROOMMATE_BUILD_MANAGER)
  roommate_add(src/manager)
endif()

if(ROOMMATE_BUILD_CLIENT OR ROOMMATE_BUILD_SERVER)
  roommate_add(src/client)
endif()

if(ROOMMATE_LINUX AND (ROOMMATE_BUILD_SERVER OR ROOMMATE_BUILD_CLIENT))
  roommate_add(src/platform/linux)
endif()

if(ROOMMATE_BUILD_CLIENT)
  roommate_add(src/platform/common)
endif()

if(ROOMMATE_WINDOWS AND ROOMMATE_BUILD_CLIENT)
  roommate_add(src/platform/windows)
endif()

# The utun client is macOS only; iOS has only the Network Extension (src/platform/app).
if(ROOMMATE_APPLE AND ROOMMATE_BUILD_CLIENT AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  roommate_add(src/platform/macos)
endif()

roommate_add(apps)
roommate_add(packaging)

if(ROOMMATE_BUILD_CLIENT AND ROOMMATE_BUILD_APP_TUNNEL)
  roommate_add(src/platform/app)
  if(ANDROID)
    roommate_add(src/platform/android)
  endif()
endif()

if(ROOMMATE_BUILD_TESTS)
  enable_testing()
  roommate_add(tests/unit)
  roommate_add(tests/browser)
  roommate_add(tests/e2e)
endif()

if(ROOMMATE_BUILD_FUZZ)
  roommate_add(tests/fuzz)
endif()
