# The library of the Android app (libroommate.so): the client's C interface for Kotlin. Gradle builds it.
add_library(roommate_android SHARED jni.cpp)
set_target_properties(roommate_android PROPERTIES OUTPUT_NAME roommate CXX_VISIBILITY_PRESET hidden)
target_link_libraries(roommate_android PRIVATE roommate::platform_app roommate::options)
# Only what Java looks for leaves the library.
target_link_options(roommate_android PRIVATE -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,-z,max-page-size=16384)
