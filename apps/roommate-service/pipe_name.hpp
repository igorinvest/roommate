#pragma once

namespace roommate::service {

// Only an administrator can make a pipe with a name that starts like this, so another program cannot take the
// service's place. The app has the same name (apps/Roommate Qt/service_socket.cpp).
inline constexpr const char* pipe_name = "\\\\.\\pipe\\ProtectedPrefix\\Administrators\\Roommate";

}
