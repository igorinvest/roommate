#include "server/fronts/stranger_page.hpp"

#include <ctime>

namespace roommate::server {

StrangerPage stranger_page(std::string_view method) {
  StrangerPage page;
  page.status = method == "CONNECT" ? 400 : 404;
  page.reason = method == "CONNECT" ? "Bad Request" : "Not Found";
  const auto title = std::to_string(page.status) + " " + std::string(page.reason);
  page.body = "<html>\r\n<head><title>" + title + "</title></head>\r\n<body>\r\n<center><h1>" + title +
              "</h1></center>\r\n<hr><center>" + std::string(stranger_server) + "</center>\r\n</body>\r\n</html>\r\n";
  return page;
}

std::string http_date() {
  const auto now = std::time(nullptr);
  std::tm utc{};
  gmtime_r(&now, &utc);
  char text[64];
  return {text, std::strftime(text, sizeof text, "%a, %d %b %Y %H:%M:%S GMT", &utc)};
}

}
