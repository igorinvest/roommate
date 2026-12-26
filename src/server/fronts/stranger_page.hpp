#pragma once

#include <string>
#include <string_view>

namespace roommate::server {

// What the HTTPS port answers to anyone who is not a client: the page of a common web server that has nothing at
// this address. The same for everyone, over HTTP/1.1 and HTTP/2.
struct StrangerPage {
  int status = 404;
  std::string_view reason;
  std::string body;
};

// Common web servers have no page for CONNECT, only an error.
StrangerPage stranger_page(std::string_view method);
inline constexpr std::string_view stranger_server = "nginx";
inline constexpr std::string_view stranger_type = "text/html";
// The time now, as in a Date header.
std::string http_date();

}
