#include "commands/https_get.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "core/base/text.hpp"
#include "net_client.hpp"

namespace roommated {

namespace {

constexpr std::size_t max_body = 16u << 20;
constexpr int max_redirects = 5;

struct Url {
  std::string host;
  std::uint16_t port = 443;
  std::string target = "/";
};

std::optional<Url> parse_url(std::string_view s) {
  constexpr std::string_view scheme = "https://";
  if (!s.starts_with(scheme)) {
    return std::nullopt;
  }
  s.remove_prefix(scheme.size());
  Url u;
  const auto slash = s.find('/');
  std::string_view authority = s.substr(0, slash);
  if (slash != std::string_view::npos) {
    u.target = std::string(s.substr(slash));
  }
  if (const auto colon = authority.rfind(':'); colon != std::string_view::npos) {
    auto port = roommate::core::parse_port(authority.substr(colon + 1));
    if (!port) {
      return std::nullopt;
    }
    u.port = *port;
    authority = authority.substr(0, colon);
  }
  if (authority.empty()) {
    return std::nullopt;
  }
  u.host = std::string(authority);
  return u;
}

std::optional<std::string> dechunk(std::string_view body) {
  std::string out;
  while (true) {
    const auto eol = body.find("\r\n");
    if (eol == std::string_view::npos) {
      return std::nullopt;
    }
    std::size_t n = 0;
    try {
      n = std::stoul(std::string(body.substr(0, eol)), nullptr, 16);
    } catch (...) {
      return std::nullopt;
    }
    body.remove_prefix(eol + 2);
    if (n == 0) {
      return out;
    }
    if (body.size() < n + 2) {
      return std::nullopt;
    }
    out.append(body.substr(0, n));
    body.remove_prefix(n + 2);
  }
}

// A header's value, or empty. `head` has the status line and the headers.
std::string_view header(std::string_view head, std::string_view name) {
  while (!head.empty()) {
    const auto eol = head.find("\r\n");
    const auto line = head.substr(0, eol);
    head.remove_prefix(eol == std::string_view::npos ? head.size() : eol + 2);
    const auto colon = line.find(':');
    if (colon != std::string_view::npos && roommate::core::ascii_lower(line.substr(0, colon)) == name) {
      return roommate::core::trim(line.substr(colon + 1));
    }
  }
  return {};
}

// The page, or where it moved to in `moved`.
std::optional<std::string> get_one(const std::string& url, const std::filesystem::path& ca, std::string& moved,
                                   std::string& error) {
  auto u = parse_url(url);
  if (!u) {
    error = "bad URL";
    return std::nullopt;
  }
  auto conn = roommate::app::Connection::to_host(u->host, u->port, std::chrono::seconds(20), error);
  const roommate::app::TlsVerify verify{ca};
  if (!conn.open() || !conn.start_tls(u->host, &verify, error)) {
    return std::nullopt;
  }
  const std::string req = "GET " + u->target + " HTTP/1.1\r\nHost: " + u->host +
                          (u->port == 443 ? "" : ":" + std::to_string(u->port)) +
                          "\r\nUser-Agent: roommated\r\nAccept: */*\r\nConnection: close\r\n\r\n";
  if (!conn.send(req)) {
    error = "cannot send request";
    return std::nullopt;
  }
  std::string raw;
  if (!conn.read_all(raw, max_body)) {
    error = "response too large";
    return std::nullopt;
  }
  const auto head_end = raw.find("\r\n\r\n");
  if (head_end == std::string::npos || !raw.starts_with("HTTP/1.")) {
    error = "malformed response";
    return std::nullopt;
  }
  const auto sp = raw.find(' ');
  const int status = sp != std::string::npos ? std::atoi(raw.c_str() + sp + 1) : 0;
  const auto head = std::string_view(raw).substr(0, head_end);
  if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
    moved = header(head, "location");
    if (moved.starts_with("/") && !moved.starts_with("//")) {
      moved = "https://" + u->host + (u->port == 443 ? "" : ":" + std::to_string(u->port)) + moved;
    }
    if (!moved.starts_with("https://")) {
      moved.clear();
      error = "redirected to something that is not https://";
    }
    return std::nullopt;
  }
  if (status != 200) {
    error = "HTTP status " + std::to_string(status);
    return std::nullopt;
  }
  std::string body = raw.substr(head_end + 4);
  if (roommate::core::ascii_lower(header(head, "transfer-encoding")) == "chunked") {
    auto d = dechunk(body);
    if (!d) {
      error = "malformed chunked response";
      return std::nullopt;
    }
    body = std::move(*d);
  } else if (const auto length = header(head, "content-length");
             !length.empty() && length != std::to_string(body.size())) {
    error = "the connection broke before the end";
    return std::nullopt;
  }
  return body;
}

}

std::optional<std::string> https_get(const std::string& url, const std::filesystem::path& ca, std::string& error) {
  std::string at = url;
  for (int i = 0; i <= max_redirects; ++i) {
    std::string moved;
    if (auto body = get_one(at, ca, moved, error); body || moved.empty()) {
      return body;
    }
    at = std::move(moved);
  }
  error = "too many redirects";
  return std::nullopt;
}

}
