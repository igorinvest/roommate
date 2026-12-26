#include "commands/selftest.hpp"

#include <algorithm>
#include <cstdio>
#include <thread>

#include "commands/json_out.hpp"
#include "core/io/address.hpp"
#include "exit_codes.hpp"
#include "machine/ports.hpp"
#include "net_client.hpp"
#include "procnet.hpp"
#include "server/fronts/reality_probe.hpp"

namespace roommated {

namespace {

using roommate::app::exit_config;
using roommate::app::exit_ok;
using roommate::app::exit_runtime;
using roommate::app::exit_usage;

void say(const std::string& text) {
  std::fprintf(stderr, "%s%s", text.c_str(), !text.empty() && text.back() == '\n' ? "" : "\n");
}

int usage() {
  std::fprintf(stderr, "usage: roommated [-c CONFIG] selftest [--domain NAME] [--json]\n");
  return exit_usage;
}

std::string upgrade_request(const std::string& host, const std::string& path) {
  return "GET " + path + " HTTP/1.1\r\nHost: " + host +
         "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: cm9vbW1hdGVkIHNldHVwIQ==\r\n"
         "Sec-WebSocket-Version: 13\r\n\r\n";
}

std::string ws_answer(roommate::app::Connection c, const std::string& host, const std::string& path) {
  if (!c.send(upgrade_request(host, path))) {
    return "cannot send the request";
  }
  const auto resp = c.read_some(2048);
  return resp.empty() ? "no answer" : roommate::app::status_line(resp);
}

std::string ws_on_socket(const std::string& socket, const std::string& path) {
  std::string error;
  auto c = roommate::app::Connection::to_unix(socket, std::chrono::seconds(5), error);
  return c.open() ? ws_answer(std::move(c), "localhost", path) : error;
}

std::string ws_over_tls(roommate::core::Endpoint at, const std::string& domain, const std::string& path) {
  std::string error;
  auto c = roommate::app::Connection::to(at, std::chrono::seconds(5), error);
  if (!c.open() || !c.start_tls(domain, nullptr, error)) {
    return error;
  }
  return ws_answer(std::move(c), domain, path);
}

}

int self_test(const DaemonConfig& cfg, const std::vector<User>& users, std::chrono::seconds wait, const Say& out,
              const std::string& domain) {
  int problems = 0;
  auto line = [&](bool ok, const std::string& what) {
    out((ok ? "ok    " : "FAIL  ") + what);
    problems += ok ? 0 : 1;
  };
  const auto enabled = std::count_if(users.begin(), users.end(), [](const User& u) { return u.enabled; });
  out(enabled > 0 ? "ok    " + std::to_string(enabled) + " enabled user(s)"
                  : "WARN  no enabled user yet: add one so a device can connect");
  const auto deadline = std::chrono::steady_clock::now() + wait;
  const auto& set = cfg.server;
  if (set.websocket && !set.websocket->unix_path.empty()) {
    const auto& ws = *set.websocket;
    auto st = ws_on_socket(ws.unix_path, ws.path);
    while (!st.starts_with("HTTP/1.1 101") && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      st = ws_on_socket(ws.unix_path, ws.path);
    }
    line(st.starts_with("HTTP/1.1 101"), "WS tunnel on " + ws.unix_path + " " + ws.path + ": " + st);
  }
  if (set.websocket && set.websocket->tls) {
    const auto& ws = *set.websocket;
    roommate::core::Endpoint at = ws.listen;
    if (at.addr.value == 0) {
      at.addr = roommate::core::Ipv4{0x7f000001};
    }
    // Without a web server in front there may be no domain; the request still needs a host.
    const auto name = !domain.empty() ? domain : !cfg.domain.empty() ? cfg.domain : at.addr.str();
    auto st = ws_over_tls(at, name, ws.path);
    while (!st.starts_with("HTTP/1.1 101") && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      st = ws_over_tls(at, name, ws.path);
    }
    line(st.starts_with("HTTP/1.1 101"), "WS tunnel over TLS on " + at.str() + " " + ws.path + ": " + st);
  } else if (set.websocket && !domain.empty()) {
    // Just after a reload nginx may still answer from a worker with the old configuration.
    const roommate::core::Endpoint at{roommate::core::Ipv4{0x7f000001}, *device_ports(cfg).websocket};
    auto st = ws_over_tls(at, domain, set.websocket->path);
    while (!st.starts_with("HTTP/1.1 101") && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      st = ws_over_tls(at, domain, set.websocket->path);
    }
    line(st.starts_with("HTTP/1.1 101"),
         "WS tunnel through the web server at https://" + domain + set.websocket->path + ": " + st);
  }
  if (set.quic) {
    const auto port = set.quic->listen.port;
    bool bound = roommate::app::udp_bound(port);
    while (!bound && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      bound = roommate::app::udp_bound(port);
    }
    line(bound, "QUIC on UDP port " + std::to_string(port) + (bound ? "" : ": nothing listens there"));
  }
  if (set.ipv6) {
    out(roommate::core::has_ipv6()
            ? "ok    this server has IPv6, and devices get it too"
            : "WARN  tunnel.ipv6 is on, but this server has no public IPv6 address or no route: devices get IPv4 only");
  }
  if (!set.reality) {
    return problems;
  }
  const auto& r = *set.reality;
  const std::string host = r.listen.addr.value == 0 ? "127.0.0.1" : r.listen.addr.str();
  const auto& sni = r.server_names.front();
  auto self = roommate::server::probe_target(host, r.listen.port, sni, std::chrono::seconds(3));
  while (!self && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    self = roommate::server::probe_target(host, r.listen.port, sni, std::chrono::seconds(3));
  }
  const std::string where = host + ":" + std::to_string(r.listen.port);
  line(self.has_value(), self ? "TLS answers on " + where : "nothing answers TLS on " + where);
  if (!self) {
    return problems;
  }
  auto cover = roommate::server::probe_target(r.target_host, r.target_port, sni, std::chrono::seconds(10));
  if (!cover) {
    out("WARN  the cover site " + r.target_host + ":" + std::to_string(r.target_port) +
        " did not answer, so the server cannot pass visitors to it");
    return problems + 1;
  }
  const bool same = self->version == cover->version && self->alpn == cover->alpn &&
                    self->chain_bytes == cover->chain_bytes && self->key == cover->key;
  line(same, same ? "visitors without a key see the cover site " + sni
                  : "visitors without a key get a different certificate than the cover site " + sni);
  return problems;
}

namespace selftest_docs {
using roommate::admin::CheckDoc;
using roommate::admin::CheckResult;
using roommate::admin::SelftestDoc;
}

int selftest_command(const std::filesystem::path& config_path, int argc, char** argv) {
  using namespace selftest_docs;
  const bool as_json = json::take_flag(argc, argv);
  std::string domain;
  for (int i = 0; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--domain" && i + 1 < argc) {
      domain = argv[++i];
    } else {
      return usage();
    }
  }
  auto cfg = load_config(config_path);
  if (!cfg) {
    if (as_json) {
      return json::fail(cfg.error(), exit_config);
    }
    roommate::app::report(cfg.error());
    return exit_config;
  }
  auto users = load_users(cfg->users);
  if (!users) {
    if (as_json) {
      return json::fail(users.error(), exit_config);
    }
    roommate::app::report(users.error());
    return exit_config;
  }
  if (domain.empty() && cfg->server.websocket && !cfg->server.websocket->unix_path.empty()) {
    domain = cfg->domain;
  }
  if (as_json) {
    SelftestDoc doc;
    // self_test words each line as "ok    ", "FAIL  " or "WARN  " and the text.
    const Say collect = [&doc](const std::string& line) {
      const std::string head = line.substr(0, 6);
      const std::string text = line.size() > 6 ? line.substr(6) : std::string();
      doc.checks.push_back({head == "ok    "   ? CheckResult::ok
                            : head == "WARN  " ? CheckResult::warn
                                               : CheckResult::fail,
                            text});
    };
    const int problems = self_test(*cfg, *users, std::chrono::seconds(10), collect, domain);
    doc.passed = problems == 0;
    json::print(doc);
    return problems == 0 ? exit_ok : exit_runtime;
  }
  const int problems = self_test(*cfg, *users, std::chrono::seconds(10), say, domain);
  say(problems == 0 ? "self-test passed" : "self-test found problems");
  return problems == 0 ? exit_ok : exit_runtime;
}

}
