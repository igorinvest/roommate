add_library(roommate_options INTERFACE)
add_library(roommate::options ALIAS roommate_options)

target_compile_options(roommate_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
  -Wno-unused-parameter
  -Werror=date-time
)

if(ROOMMATE_WERROR)
  target_compile_options(roommate_options INTERFACE -Werror)
endif()

if(ROOMMATE_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize=function -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

if(ROOMMATE_BUILD_FUZZ)
  add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

set(ROOMMATE_GENERATED_DIR ${CMAKE_BINARY_DIR}/generated)
