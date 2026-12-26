#define TOML_EXCEPTIONS 0
#include "config/config.hpp"

#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <set>

#include <toml++/toml.hpp>

#include "core/base/base64.hpp"
#include "core/base/text.hpp"
#include "core/reality/reality.hpp"

namespace roommated {

namespace {

namespace srv = roommate::server;
using roommate::core::Endpoint;
using roommate::core::Ipv4;
using roommate::core::Ipv4Prefix;

AppError err(const std::filesystem::path& file, std::string where, std::string what) {
  return AppError{file.string(), std::move(where), std::move(what)};
}

AppError syntax_error(const std::filesystem::path& path, const toml::parse_error& e) {
  return err(path, "line " + std::to_string(e.source().begin.line), std::string(e.description()));
}

// What the loader fills while it reads one file: the config, and the sections that may be switched
// off, which become part of the server settings only when they are on.
struct Draft {
  DaemonConfig c;
  srv::RealitySettings reality;
  srv::WebSocketSettings ws;
  srv::QuicSettings quic;
  // How clients can trust the WebSocket way: "web-server", "roommate" or "files"; empty: not in
  // the file.
  std::string ws_certificate;
  Endpoint ws_address{Ipv4{0}, 443};
  std::string ws_cert;
  std::string ws_key;

  // The files to use without a web server in front: Roommate's own certificate, or the operator's.
  srv::TlsFiles own_files() const {
    if (ws_certificate == "roommate") {
      const auto own = c.own_certificate.string();
      return {own, own};
    }
    // Without files: the certificate sent with `config import-certificate`.
    const auto sent = c.uploaded_certificate().string();
    return ws_cert.empty() ? srv::TlsFiles{sent, sent} : srv::TlsFiles{ws_cert, ws_key};
  }
  // Behind a web server: a copy of the website's certificate, or the files that were named.
  srv::TlsFiles website_files() const {
    const auto copy = c.website_certificate().string();
    return ws_cert.empty() ? srv::TlsFiles{copy, copy} : srv::TlsFiles{ws_cert, ws_key};
  }
  // The server itself takes HTTPS connections with this certificate.
  bool own_https() const { return ws_certificate == "roommate" || ws_certificate == "files"; }
};

// Stores one value; returns what is wrong with it, or an empty string.
using Store = std::string (*)(const toml::node&, Draft&);

struct Entry {
  KeyInfo info;
  bool required;
  Store store;
};

std::optional<std::string> text_of(const toml::node& n) { return n.value<std::string>(); }

std::optional<std::int64_t> integer_of(const toml::node& n) {
  return n.is_integer() ? n.value<std::int64_t>() : std::nullopt;
}

std::string integer_in(const toml::node& n, std::int64_t min, std::int64_t max, unsigned& out) {
  auto v = integer_of(n);
  if (!v || *v < min || *v > max) {
    return "expected a number from " + std::to_string(min) + " to " + std::to_string(max);
  }
  out = static_cast<unsigned>(*v);
  return {};
}

std::string boolean(const toml::node& n, bool& out) {
  auto v = n.value<bool>();
  if (!v || !n.is_boolean()) {
    return "expected true or false";
  }
  out = *v;
  return {};
}

std::string text(const toml::node& n, std::string& out) {
  auto v = text_of(n);
  if (!v) {
    return "expected a string in quotes";
  }
  out = *v;
  return {};
}

std::string path(const toml::node& n, std::filesystem::path& out) {
  std::string v;
  if (auto e = text(n, v); !e.empty()) {
    return e;
  }
  out = v;
  return {};
}

std::string endpoint(const toml::node& n, Endpoint& out) {
  auto v = text_of(n);
  auto e = v ? Endpoint::parse(*v) : std::nullopt;
  if (!e) {
    return "expected address:port, such as 0.0.0.0:443";
  }
  out = *e;
  return {};
}

std::string congestion(const toml::node& n, std::string& out) {
  auto v = text_of(n);
  if (!v || (*v != "bbr" && *v != "cubic" && *v != "system")) {
    return "expected bbr, cubic or system";
  }
  out = *v == "system" ? std::string{} : *v;
  return {};
}

template <typename F>
std::string each(const toml::node& n, F&& f) {
  const auto* arr = n.as_array();
  if (arr == nullptr) {
    return "expected a list in [ ]";
  }
  for (const auto& el : *arr) {
    if (auto e = f(el); !e.empty()) {
      return e;
    }
  }
  return {};
}

std::string ignore(const toml::node&, Draft&) { return {}; }

// The settings of server.toml, in the order they are checked and listed.
const Entry entries[] = {
    {{"tunnel", "interface", SettingKind::text, "roommated0", "Name of the tunnel network interface."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       const bool ok = v && !v->empty() && v->size() <= 15 && std::all_of(v->begin(), v->end(), [](char c) {
                         return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                c == '_' || c == '-' || c == '.';
                       });
       if (!ok) {
         return "expected 1-15 letters, digits, '_', '-' or '.'";
       }
       d.c.server.tun_name = *v;
       return {};
     }},
    {{"tunnel", "pool", SettingKind::text, "", "Private address range for clients, such as 10.66.0.0/24."},
     true,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       auto p = v ? Ipv4Prefix::parse(*v) : std::nullopt;
       if (!p || p->len < 8 || p->len > 30) {
         return "expected an IPv4 prefix from /8 to /30, such as 10.66.0.0/24";
       }
       d.c.server.pool = *p;
       return {};
     }},
    {{"tunnel", "mtu", SettingKind::integer, "1280", "Packet size inside the tunnel."},
     false,
     +[](const toml::node& n, Draft& d) { return integer_in(n, 576, 9000, d.c.server.mtu); }},
    {{"tunnel", "ipv6", SettingKind::boolean, "false",
      "Give clients IPv6 through the VPN. The server needs IPv6 itself."},
     false,
     +[](const toml::node& n, Draft& d) { return boolean(n, d.c.server.ipv6); }},
    {{"tunnel", "dns", SettingKind::texts, "", "DNS servers that clients use through the tunnel."},
     false,
     +[](const toml::node& n, Draft& d) {
       d.c.server.dns.clear();
       return each(n, [&](const toml::node& el) -> std::string {
         auto v = text_of(el);
         auto a = v ? Ipv4::parse(*v) : std::nullopt;
         if (!a) {
           return "expected IPv4 addresses";
         }
         d.c.server.dns.push_back(*a);
         return {};
       });
     }},
    {{"tunnel", "streams", SettingKind::boolean, "true", "Let clients open TCP streams instead of sending packets."},
     false,
     +[](const toml::node& n, Draft& d) { return boolean(n, d.c.server.streams.enabled); }},
    {{"tunnel", "max_streams", SettingKind::integer, "256", "TCP streams open at once, per client."},
     false,
     +[](const toml::node& n, Draft& d) { return integer_in(n, 1, 4096, d.c.server.streams.max_streams); }},
    {{"tunnel", "max_devices", SettingKind::integer, "10", "Devices one user may have connected at once."},
     false,
     +[](const toml::node& n, Draft& d) { return integer_in(n, 1, 65535, d.c.server.max_devices); }},
    {{"tunnel", "blocked_ports", SettingKind::integers, "25",
      "Destination ports clients may not connect to; [] for none."},
     false,
     +[](const toml::node& n, Draft& d) {
       d.c.server.ports.blocked.clear();
       return each(n, [&](const toml::node& el) -> std::string {
         auto v = integer_of(el);
         if (!v || *v < 1 || *v > 65535) {
           return "expected ports 1-65535";
         }
         d.c.server.ports.blocked.push_back(static_cast<std::uint16_t>(*v));
         return {};
       });
     }},
    {{"tunnel", "only_allowed_ports", SettingKind::boolean, "false", "Close every port that is not in allowed_ports."},
     false,
     +[](const toml::node& n, Draft& d) { return boolean(n, d.c.server.ports.only_allowed); }},
    {{"tunnel", "allowed_ports", SettingKind::texts,
      "80, 443, 465, 587, 993, 995, 3478-3481, 5223, 5228-5230, 19302-19309",
      "Destination ports clients may connect to with only_allowed_ports, such as [\"443\", \"5228-5230\"]."},
     false,
     +[](const toml::node& n, Draft& d) {
       auto& allowed = d.c.server.ports.allowed;
       allowed.clear();
       auto e = each(n, [&](const toml::node& el) -> std::string {
         const auto v = text_of(el).value_or("");
         const auto dash = v.find('-');
         const auto first = roommate::core::parse_port(v.substr(0, dash));
         const auto last = dash == std::string::npos ? first : roommate::core::parse_port(v.substr(dash + 1));
         if (!first || !last || *first == 0 || *last < *first) {
           return "expected ports or ranges in quotes, such as \"443\" or \"5228-5230\"";
         }
         allowed.push_back({*first, *last});
         return {};
       });
       return e.empty() && allowed.empty() ? std::string("at least one port is required") : e;
     }},

    {{"reality", "enabled", SettingKind::boolean, "true", "Accept REALITY clients."}, false, ignore},
    {{"reality", "listen", SettingKind::text, "0.0.0.0:443", "Address and TCP port for REALITY clients."},
     false,
     +[](const toml::node& n, Draft& d) { return endpoint(n, d.reality.listen); }},
    {{"reality", "target", SettingKind::text, "", "The website to pretend to be, as host:port."},
     true,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (!v) {
         return "expected host:port";
       }
       std::string host = *v;
       std::uint16_t port = 443;
       if (const auto colon = host.rfind(':'); colon != std::string::npos) {
         auto p = roommate::core::parse_port(std::string_view(host).substr(colon + 1));
         if (!p) {
           return "expected host:port";
         }
         port = *p;
         host.resize(colon);
       }
       if (!roommate::core::valid_host_name(host)) {
         return "expected host:port";
       }
       d.reality.target_host = host;
       d.reality.target_port = port;
       return {};
     }},
    {{"reality", "server_names", SettingKind::texts, "",
      "Site names clients may use; the first goes into client profiles. Empty: the target's name."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       d.reality.server_names.clear();
       auto e = each(n, [&](const toml::node& el) -> std::string {
         auto v = text_of(el);
         if (!v || !roommate::core::valid_host_name(*v)) {
           return "expected host names";
         }
         d.reality.server_names.push_back(roommate::core::ascii_lower(*v));
         return {};
       });
       return e;
     }},
    {{"reality", "private_key", SettingKind::text, "", "The server's key, from roommated --reality-keygen."},
     true,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       auto key = v ? roommate::core::base64::decode(*v) : roommate::core::Result<std::vector<std::uint8_t>>{};
       if (!v || !key || key->size() != d.reality.private_key.size()) {
         return "expected 32 bytes in base64";
       }
       std::copy(key->begin(), key->end(), d.reality.private_key.begin());
       return {};
     }},
    {{"reality", "short_ids", SettingKind::texts, "", "Up to 16 hexadecimal digits each, an even number of them."},
     true,
     +[](const toml::node& n, Draft& d) -> std::string {
       d.reality.short_ids.clear();
       auto e = each(n, [&](const toml::node& el) -> std::string {
         auto v = text_of(el);
         auto id = v ? roommate::core::reality::parse_short_id(*v) : std::nullopt;
         if (!id) {
           return "expected up to 16 hex digits";
         }
         d.reality.short_ids.push_back(*id);
         return {};
       });
       if (e.empty() && d.reality.short_ids.empty()) {
         return "at least one short id is required";
       }
       return e;
     }},
    {{"reality", "max_time_diff_s", SettingKind::integer, "120", "How far a client's clock may differ, in seconds."},
     false,
     +[](const toml::node& n, Draft& d) { return integer_in(n, 10, 3600, d.reality.max_time_diff_s); }},
    {{"reality", "shaping", SettingKind::text, "reality", "reality pads traffic to hide its shape; off turns it off."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (!v || (*v != "reality" && *v != "off")) {
         return "expected reality or off";
       }
       d.c.reality_shaping = *v == "reality";
       return {};
     }},
    {{"reality", "congestion", SettingKind::text, "bbr", "TCP congestion control: bbr, cubic or system."},
     false,
     +[](const toml::node& n, Draft& d) { return congestion(n, d.reality.congestion); }},

    {{"websocket", "enabled", SettingKind::boolean, "true", "Accept WebSocket clients."}, false, ignore},
    {{"websocket", "certificate", SettingKind::text, "web-server",
      "web-server: your web server in front has it; roommate: Roommate makes one; files: cert and key."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (!v || (*v != "web-server" && *v != "roommate" && *v != "files")) {
         return "expected web-server, roommate or files";
       }
       d.ws_certificate = *v;
       return {};
     }},
    {{"websocket", "address", SettingKind::text, "0.0.0.0:443",
      "Address and TCP port for clients, without a web server in front."},
     false,
     +[](const toml::node& n, Draft& d) { return endpoint(n, d.ws_address); }},
    {{"websocket", "listen", SettingKind::text, "127.0.0.1:8080",
      "Where your web server passes clients on: unix:/path or address:port."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (v && v->starts_with("unix:")) {
         d.ws.unix_path = v->substr(5);
         if (d.ws.unix_path.empty() || d.ws.unix_path.front() != '/' || d.ws.unix_path.size() > 100) {
           return "expected unix:/absolute/path (at most 100 characters)";
         }
         return {};
       }
       auto e = v ? Endpoint::parse(*v) : std::nullopt;
       if (!e) {
         return "expected address:port or unix:/path";
       }
       d.ws.listen = *e;
       return {};
     }},
    {{"websocket", "path", SettingKind::text, "/tunnel", "The tunnel path; everything else gets 404 Not Found."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (!v || !roommate::core::valid_url_path(*v)) {
         return "expected /path: 2-64 characters, letters, digits, '/', '-', '_', '.'";
       }
       d.ws.path = *v;
       return {};
     }},
    {{"websocket", "domain", SettingKind::text, "", "Your domain; it goes into client profiles."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (!v || (!v->empty() && !roommate::core::valid_host_name(*v))) {
         return "expected a domain name such as vpn.example.com";
       }
       d.c.domain = roommate::core::ascii_lower(*v);
       return {};
     }},
    {{"websocket", "cert", SettingKind::text, "",
      "Certificate file (full chain, PEM) for files; with web-server, for QUIC."},
     false,
     +[](const toml::node& n, Draft& d) { return text(n, d.ws_cert); }},
    {{"websocket", "key", SettingKind::text, "", "Key file (PEM) of the certificate."},
     false,
     +[](const toml::node& n, Draft& d) { return text(n, d.ws_key); }},
    {{"websocket", "congestion", SettingKind::text, "bbr", "TCP congestion control: bbr, cubic or system."},
     false,
     +[](const toml::node& n, Draft& d) { return congestion(n, d.ws.congestion); }},

    {{"quic", "enabled", SettingKind::boolean, "true", "Offer QUIC to WebSocket clients."}, false, ignore},
    {{"quic", "listen", SettingKind::text, "", "Address and UDP port, such as 0.0.0.0:443."},
     true,
     +[](const toml::node& n, Draft& d) { return endpoint(n, d.quic.listen); }},
    {{"quic", "public_port", SettingKind::integer, "", "The UDP port clients use, if a firewall maps it to another."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       unsigned port = 0;
       if (auto e = integer_in(n, 1, 65535, port); !e.empty()) {
         return e;
       }
       d.quic.advertise = {{"", static_cast<std::uint16_t>(port)}};
       return {};
     }},
    {{"quic", "retry_min_s", SettingKind::integer, "30",
      "How long a client waits before trying QUIC again, in seconds."},
     false,
     +[](const toml::node& n, Draft& d) { return integer_in(n, 1, 3600, d.quic.retry_min_s); }},

    {{"relay", "enabled", SettingKind::boolean, "false",
      "Let browsers use the server as an HTTPS proxy, on websocket.address and with that certificate."},
     false,
     ignore},

    {{"routing", "mode", SettingKind::text, "listed", "listed: only the catalog's services; full: all traffic."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (!v || (*v != "full" && *v != "listed")) {
         return "expected full or listed";
       }
       d.c.server.routing = *v == "listed" ? srv::RoutingMode::listed : srv::RoutingMode::full;
       return {};
     }},
    {{"routing", "catalog", SettingKind::text, "/etc/roommate/catalog.toml", "Catalog file."},
     false,
     +[](const toml::node& n, Draft& d) { return path(n, d.c.catalog); }},
    {{"routing", "ranges", SettingKind::text, "/var/lib/roommated/ranges.toml", "Where downloaded ranges are saved."},
     false,
     +[](const toml::node& n, Draft& d) { return path(n, d.c.ranges); }},
    {{"routing", "ripe_url", SettingKind::text,
      "https://stat.ripe.net/data/announced-prefixes/data.json?resource=AS{asn}",
      "Where network ranges are downloaded from; {asn} is replaced."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto e = text(n, d.c.ripe_url);
       return e.empty() && !d.c.ripe_url.starts_with("https://") ? "expected an https:// URL" : e;
     }},
    {{"routing", "lists_url", SettingKind::text,
      "https://github.com/v2fly/domain-list-community/releases/latest/download/dlc.dat_plain.yml",
      "Where the community lists of sites are downloaded from."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto e = text(n, d.c.lists_url);
       return e.empty() && !d.c.lists_url.starts_with("https://") ? "expected an https:// URL" : e;
     }},
    {{"routing", "sources_ca", SettingKind::text, "", "Trusted certificates for downloads; empty: the system's."},
     false,
     +[](const toml::node& n, Draft& d) { return path(n, d.c.sources_ca); }},
    {{"routing", "resolver", SettingKind::text, "",
      "DNS server the server uses to look up listed names; empty: the first of tunnel.dns."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       auto a = v ? Ipv4::parse(*v) : std::nullopt;
       if (!a) {
         return "expected an IPv4 address";
       }
       d.c.server.resolver = *a;
       return {};
     }},
    {{"routing", "fake_range", SettingKind::text, "198.18.0.0/15", "Addresses handed out for listed names."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       auto p = v ? Ipv4Prefix::parse(*v) : std::nullopt;
       if (!p || p->len < 8 || p->len > 24) {
         return "expected an IPv4 prefix from /8 to /24";
       }
       d.c.server.fake_range = *p;
       return {};
     }},

    {{"server", "users", SettingKind::text, "/etc/roommate/users.toml", "Users file."},
     false,
     +[](const toml::node& n, Draft& d) { return path(n, d.c.users); }},
    {{"server", "certificate", SettingKind::text, "/var/lib/roommated/certificate.pem",
      "Where Roommate keeps the certificate it makes, with its key."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto e = path(n, d.c.own_certificate);
       return e.empty() && d.c.own_certificate.empty() ? "expected a file name" : e;
     }},
    {{"server", "control", SettingKind::text, "/run/roommated/control.sock",
      "Local socket that commands use to apply their changes at once; empty turns it off."},
     false,
     +[](const toml::node& n, Draft& d) { return path(n, d.c.control); }},
    {{"server", "usage", SettingKind::text, "/var/lib/roommated/usage.toml",
      "Where the server keeps each user's traffic, this month and in all; empty turns it off."},
     false,
     +[](const toml::node& n, Draft& d) { return path(n, d.c.usage); }},

    {{"log", "level", SettingKind::text, "info", "debug, info, warn or error."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (!v || (*v != "debug" && *v != "info" && *v != "warn" && *v != "error")) {
         return "expected debug, info, warn or error";
       }
       d.c.log_level = *v;
       return {};
     }},
    {{"log", "format", SettingKind::text, "text", "text for people; kv for scripts (event=NAME key=value ...)."},
     false,
     +[](const toml::node& n, Draft& d) -> std::string {
       auto v = text_of(n);
       if (!v || (*v != "text" && *v != "kv")) {
         return "expected text or kv";
       }
       d.c.log_format = *v;
       return {};
     }},
    {{"log", "stats_interval_s", SettingKind::integer, "300",
      "How often the server logs its counters; 0 turns it off."},
     false,
     +[](const toml::node& n, Draft& d) { return integer_in(n, 0, 86400, d.c.stats_interval_s); }},
};

constexpr std::string_view optional_sections[] = {"reality", "websocket", "quic", "relay"};

bool known(std::string_view section, std::string_view name) {
  return std::any_of(std::begin(entries), std::end(entries),
                     [&](const Entry& e) { return e.info.section == section && e.info.name == name; });
}

// Where and what for a problem the server library finds in a combination of settings.
std::pair<std::string, std::string> describe(srv::SettingsProblem p) {
  switch (p) {
    case srv::SettingsProblem::tun_name:
      return {"tunnel.interface", "expected 1-15 characters"};
    case srv::SettingsProblem::pool:
      return {"tunnel.pool", "expected an IPv4 prefix from /8 to /30"};
    case srv::SettingsProblem::mtu:
      return {"tunnel.mtu", "expected a number from 576 to 9000"};
    case srv::SettingsProblem::mtu_for_ipv6:
      return {"tunnel.mtu", "must be at least 1280 with ipv6 = true"};
    case srv::SettingsProblem::websocket_path:
      return {"websocket.path", "expected /path"};
    case srv::SettingsProblem::websocket_tls_on_unix_socket:
      return {"websocket", "cert and key need listen = \"address:port\", not a Unix socket"};
    case srv::SettingsProblem::websocket_and_reality_share_a_port:
      return {"websocket.listen", "uses the same TCP port as reality.listen; choose another, such as 8443"};
    case srv::SettingsProblem::relay_and_reality_share_a_port:
      return {"websocket.address",
              "the relay would use the same TCP port as reality.listen; choose another, such as 0.0.0.0:8443"};
    case srv::SettingsProblem::fake_range:
      return {"routing.fake_range", "expected an IPv4 prefix from /8 to /24"};
    case srv::SettingsProblem::fake_range_overlaps_pool:
      return {"routing.fake_range", "overlaps tunnel.pool; choose ranges that do not overlap"};
    case srv::SettingsProblem::no_way_in:
      return {"server", "no way in is enabled: enable [reality] or [websocket]"};
  }
  return {"server", "invalid settings"};
}

std::expected<DaemonConfig, AppError> config_from(const toml::parse_result& parsed, const std::filesystem::path& file,
                                                  std::initializer_list<std::string_view> only_sections = {}) {
  if (!parsed) {
    return std::unexpected(syntax_error(file, parsed.error()));
  }
  const toml::table& t = parsed.table();
  Draft d;

  for (const auto& [sec, node] : t) {
    const auto* table = node.as_table();
    const std::string_view sname = sec.str();
    const bool known_section =
        std::any_of(std::begin(entries), std::end(entries), [&](const Entry& e) { return e.info.section == sname; });
    if (table == nullptr || !known_section) {
      d.c.unknown.push_back(std::string(sname));
      continue;
    }
    for (const auto& [key, value] : *table) {
      if (!known(sname, key.str())) {
        d.c.unknown.push_back(std::string(sname) + "." + std::string(key.str()));
      }
    }
  }

  std::set<std::string_view> on = {"tunnel", "routing", "server", "log"};
  for (auto name : optional_sections) {
    const auto* sec = t[name].as_table();
    if (sec == nullptr) {
      continue;
    }
    bool enabled = name != "relay";
    if (const auto* e = sec->get("enabled")) {
      if (auto problem = boolean(*e, enabled); !problem.empty()) {
        return std::unexpected(err(file, std::string(name) + ".enabled", problem));
      }
    }
    if (enabled) {
      on.insert(name);
    }
  }

  for (const auto& e : entries) {
    const auto& k = e.info;
    const bool wanted = only_sections.size() == 0 ||
                        std::find(only_sections.begin(), only_sections.end(), k.section) != only_sections.end();
    // The relay uses WebSocket's address, domain and certificate, also when WebSocket is off.
    const bool used = on.contains(k.section) || (k.section == "websocket" && on.contains("relay"));
    if (!used || !wanted) {
      continue;
    }
    const std::string where = std::string(k.section) + "." + std::string(k.name);
    const auto* sec = t[k.section].as_table();
    const auto* value = sec != nullptr ? sec->get(k.name) : nullptr;
    if (value == nullptr) {
      if (e.required) {
        return std::unexpected(err(file, where, "required"));
      }
      continue;
    }
    if (auto problem = e.store(*value, d); !problem.empty()) {
      return std::unexpected(err(file, where, problem));
    }
  }
  if (only_sections.size() != 0) {
    return std::move(d.c);
  }

  auto& s = d.c.server;
  if (on.contains("reality")) {
    if (auto& r = d.reality; r.server_names.empty()) {
      if (!roommate::core::valid_host_name(r.target_host) || Ipv4::parse(r.target_host)) {
        return std::unexpected(
            err(file, "reality.server_names", "required, because the target has no name of its own"));
      }
      r.server_names = {roommate::core::ascii_lower(r.target_host)};
    }
    s.reality = std::move(d.reality);
  }
  if (on.contains("websocket") || on.contains("relay")) {
    if (d.ws_certificate.empty() && (!d.ws_cert.empty() || !d.ws_key.empty())) {
      return std::unexpected(err(file, "websocket.certificate", "set it to \"files\" to use cert and key"));
    }
    const bool used = d.ws_certificate == "files" || on.contains("quic") || on.contains("relay");
    if (d.ws_certificate != "roommate" && used && d.ws_cert.empty() != d.ws_key.empty()) {
      return std::unexpected(err(file, d.ws_cert.empty() ? "websocket.cert" : "websocket.key",
                                 "the certificate file and its key file go together"));
    }
  }
  if (on.contains("relay")) {
    auto& relay = s.relay.emplace();
    relay.listen = d.ws_address;
    relay.tls = d.own_https() ? d.own_files() : d.website_files();
    relay.congestion = d.ws.congestion;
  }
  if (on.contains("websocket")) {
    if (d.own_https()) {
      d.ws.tls = d.own_files();
      d.ws.listen = d.ws_address;
      d.ws.unix_path.clear();
    }
    s.websocket = std::move(d.ws);
  }
  if (auto problem = srv::check(s)) {
    auto [where, what] = describe(*problem);
    if (*problem == srv::SettingsProblem::websocket_and_reality_share_a_port && s.websocket->tls) {
      where = "websocket.address";
    }
    return std::unexpected(err(file, where, what));
  }
  if (on.contains("quic")) {
    if (!s.websocket) {
      return std::unexpected(
          err(file, "quic", "needs [websocket] on: WebSocket clients are the ones that move to QUIC"));
    }
    // One certificate for both: WebSocket's own, or the website's when a web server is in front.
    const auto files = s.websocket->tls ? *s.websocket->tls : d.website_files();
    d.quic.cert_file = files.cert_file;
    d.quic.key_file = files.key_file;
    s.quic = std::move(d.quic);
  }
  if (d.c.listed() && d.c.catalog.empty()) {
    return std::unexpected(err(file, "routing.catalog", "required in listed mode"));
  }
  return std::move(d.c);
}

}

std::span<const KeyInfo> config_keys() {
  static const std::vector<KeyInfo> keys = [] {
    std::vector<KeyInfo> out;
    for (const auto& e : entries) {
      out.push_back(e.info);
    }
    return out;
  }();
  return keys;
}

const KeyInfo* find_key(std::string_view dotted) {
  for (const auto& k : config_keys()) {
    if (dotted.size() == k.section.size() + 1 + k.name.size() && dotted.starts_with(k.section) &&
        dotted[k.section.size()] == '.' && dotted.ends_with(k.name)) {
      return &k;
    }
  }
  return nullptr;
}

Website website(const DaemonConfig& cfg) {
  if (const auto& r = cfg.server.reality) {
    const bool here = r->target_host == "localhost" || r->target_host.starts_with("127.");
    return {here ? SiteKind::own : SiteKind::other, r->server_names.front()};
  }
  const bool behind = cfg.server.websocket && !cfg.server.websocket->tls;
  return {behind ? SiteKind::own : SiteKind::none, cfg.domain};
}

bool uses_website_certificate(const DaemonConfig& cfg) {
  const auto copy = cfg.website_certificate();
  return (cfg.server.quic && cfg.server.quic->cert_file == copy) ||
         (cfg.server.relay && cfg.server.relay->tls.cert_file == copy);
}

std::expected<DaemonConfig, AppError> load_config(const std::filesystem::path& path) {
  return config_from(toml::parse_file(path.string()), path);
}

std::expected<DaemonConfig, AppError> parse_config(std::string_view text, const std::filesystem::path& path) {
  return config_from(toml::parse(text, path.string()), path);
}

std::expected<DaemonConfig, AppError> load_sources_config(const std::filesystem::path& path) {
  return config_from(toml::parse_file(path.string()), path, {"routing", "server"});
}

}
