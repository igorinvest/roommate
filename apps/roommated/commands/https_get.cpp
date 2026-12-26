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

}

std::optional<std::string> https_get(const std::string& url, const std::filesystem::path& ca, std::string& error) {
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
  if (status != 200) {
    error = "HTTP status " + std::to_string(status);
    return std::nullopt;
  }
  const std::string head = roommate::core::ascii_lower(std::string_view(raw).substr(0, head_end));
  std::string body = raw.substr(head_end + 4);
  if (head.find("transfer-encoding: chunked") != std::string::npos) {
    auto d = dechunk(body);
    if (!d) {
      error = "malformed chunked response";
      return std::nullopt;
    }
    body = std::move(*d);
  }
  return body;
}

}
