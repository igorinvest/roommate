#include "platform/apple/tunnel.h"

#include <TargetConditionals.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "client/client.hpp"
#include "client/connection/ws_client.hpp"
#include "client/profile/import_link.hpp"
#include "client/profile/profile.hpp"
#include "core/base/ranges.hpp"
#include "core/tunnel/shaping.hpp"
#include "messages.hpp"

#if TARGET_OS_OSX
#include "platform/macos/dns.hpp"
#else
#include <arpa/inet.h>
#include <resolv.h>
#endif

namespace client = roommate::client;
namespace core = roommate::core;

namespace {

char* dup(std::string_view s) {
  auto* out = static_cast<char*>(std::malloc(s.size() + 1));
  if (out != nullptr) {
    std::memcpy(out, s.data(), s.size());
    out[s.size()] = '\0';
  }
  return out;
}

void set(char** out, std::string_view s) {
  if (out != nullptr) {
    *out = dup(s);
  }
}

// A small JSON writer: our values are plain strings, numbers and booleans.
class Json {
public:
  Json& raw(std::string_view s) {
    out_ += s;
    return *this;
  }
  Json& str(std::string_view s) {
    out_ += '"';
    for (const char c : s) {
      switch (c) {
        case '"':
          out_ += "\\\"";
          break;
        case '\\':
          out_ += "\\\\";
          break;
        case '\n':
          out_ += "\\n";
          break;
        case '\r':
          out_ += "\\r";
          break;
        case '\t':
          out_ += "\\t";
          break;
        default:
          if (static_cast<unsigned char>(c) < 0x20) {
            char b[8];
            std::snprintf(b, sizeof(b), "\\u%04x", static_cast<unsigned>(c));
            out_ += b;
          } else {
            out_ += c;
          }
      }
    }
    out_ += '"';
    return *this;
  }
  Json& key(std::string_view k) {
    comma();
    str(k);
    out_ += ':';
    first_ = true;
    return *this;
  }
  Json& item() {
    comma();
    return *this;
  }
  Json& num(std::int64_t v) {
    out_ += std::to_string(v);
    first_ = false;
    return *this;
  }
  Json& boolean(bool v) {
    out_ += v ? "true" : "false";
    first_ = false;
    return *this;
  }
  Json& open(char c) {
    out_ += c;
    first_ = true;
    return *this;
  }
  Json& close(char c) {
    out_ += c;
    first_ = false;
    return *this;
  }
  Json& value(std::string_view s) {
    str(s);
    first_ = false;
    return *this;
  }
  const std::string& text() const { return out_; }

private:
  void comma() {
    if (!first_) {
      out_ += ',';
    }
    first_ = true;
  }
  std::string out_;
  bool first_ = true;
};

std::string profile_error_text(const client::ProfileError& e) {
  std::string what;
  switch (e.problem) {
    case client::ProfileProblem::syntax:
      return "the profile is not valid TOML (line " + std::to_string(e.line) + ")";
    case client::ProfileProblem::required:
      what = "is missing";
      break;
    case client::ProfileProblem::wrong_type:
      what = "has the wrong type";
      break;
    case client::ProfileProblem::out_of_range:
      what = "is out of range";
      break;
    case client::ProfileProblem::not_a_choice:
      what = "is not one of the allowed values";
      break;
    case client::ProfileProblem::bad_format:
      what = "is malformed";
      break;
  }
  return "the profile's \"" + e.key + "\" " + what;
}

class Tunnel;

class Flow final : public client::PacketFlow {
public:
  explicit Flow(const rm_callbacks& cb) : cb_(cb) {}

  core::Status start(unsigned, Inbound inbound) override {
    std::lock_guard lock(mu_);
    inbound_ = std::move(inbound);
    return {};
  }
  void write(Packets packets) override {
    out_.clear();
    out_.reserve(packets.size());
    for (const auto& p : packets) {
      out_.push_back(rm_packet{p.data(), p.size()});
    }
    if (cb_.write_packets != nullptr && !out_.empty()) {
      cb_.write_packets(cb_.context, out_.data(), out_.size());
    }
  }
  void stop() override {
    std::lock_guard lock(mu_);
    inbound_ = nullptr;
  }
  std::string name() const override { return "utun"; }

  void inbound(const rm_packet* packets, std::size_t count) {
    std::vector<std::span<const std::uint8_t>> batch;
    batch.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      if (packets[i].data != nullptr && packets[i].length > 0) {
        batch.emplace_back(packets[i].data, packets[i].length);
      }
    }
    std::lock_guard lock(mu_);
    if (inbound_ && !batch.empty()) {
      inbound_(Packets(batch));
    }
  }

private:
  rm_callbacks cb_;
  std::mutex mu_;
  Inbound inbound_;
  std::vector<rm_packet> out_;
};

std::vector<core::Ipv4> resolvers() {
#if TARGET_OS_OSX
  return roommate::platform::mac::DnsOverride::system_servers("roommate-ne");
#else
  std::vector<core::Ipv4> out;
  struct __res_state st{};
  if (res_ninit(&st) != 0) {
    return out;
  }
  res_sockaddr_union servers[8];
  const int n = res_getservers(&st, servers, 8);
  for (int i = 0; i < n; ++i) {
    if (servers[i].sin.sin_family == AF_INET) {
      out.push_back(core::Ipv4{ntohl(servers[i].sin.sin_addr.s_addr)});
    }
  }
  res_ndestroy(&st);
  return out;
#endif
}

class Network final : public client::NetworkSettings {
public:
  explicit Network(const rm_callbacks& cb) : cb_(cb) {}

  core::Status apply(const std::string&, const client::TunnelConfig& cfg) override {
    cfg_ = cfg;
    applied_dns_ = cfg.dns;
    return send();
  }
  core::Status update_routes(const std::string&, const std::vector<core::capsule::IpRange>& routes) override {
    if (!cfg_) {
      return core::fail(core::Errc::unsupported);
    }
    cfg_->routes = routes;
    return send();
  }
  std::vector<core::Ipv4> system_dns() override {
    std::vector<core::Ipv4> out;
    // The system's resolvers, without the ones this tunnel set: names outside the chosen services
    // go there directly.
    for (const auto& ip : resolvers()) {
      if (std::find(applied_dns_.begin(), applied_dns_.end(), ip) == applied_dns_.end()) {
        out.push_back(ip);
      }
    }
    return out;
  }
  void revert() override { cfg_.reset(); }

private:
  core::Status send() {
    if (cb_.apply_network == nullptr) {
      return core::fail(core::Errc::unsupported);
    }
    const auto& c = *cfg_;
    Json j;
    j.open('{').key("address").value(c.address.str()).key("prefix").num(c.prefix_len).key("mtu").num(c.mtu);
    j.key("dns").open('[');
    for (const auto& d : c.dns) {
      j.item().value(d.str());
    }
    j.close(']');
    auto routes = core::capsule::from_ip_ranges(c.routes);
    if (!c.address6) {
      routes.v6 = {};
    }
    // Whether they hold every address of that kind.
    const auto add = [&j](std::string_view key, const auto& set) {
      bool all = false;
      j.key(key).open('[');
      for (const auto& p : set.to_prefixes()) {
        all = all || p.len == 0;
        j.item().open('{').key("address").value(p.network().str()).key("prefix").num(p.len).close('}');
      }
      j.close(']');
      return all;
    };
    const bool all = add("routes", routes.v4);
    j.key("address6").value(c.address6 ? c.address6->str() : "");
    const bool all6 = add("routes6", routes.v6);
    // A full tunnel takes IPv6 too, or it would go around it.
    j.key("block_ipv6").boolean(all && !all6).close('}');
    return cb_.apply_network(cb_.context, j.text().c_str()) == 0 ? core::Status{} : core::fail(core::Errc::unsupported);
  }

  rm_callbacks cb_;
  std::optional<client::TunnelConfig> cfg_;
  std::vector<core::Ipv4> applied_dns_;
};

class Watch final : public client::NetWatch {
public:
  core::Status start(core::Loop& loop, std::function<void()> on_change) override {
    std::lock_guard lock(mu_);
    loop_ = &loop;
    on_change_ = std::move(on_change);
    return {};
  }
  void stop() override {
    std::lock_guard lock(mu_);
    loop_ = nullptr;
    on_change_ = nullptr;
  }
  void changed() {
    std::lock_guard lock(mu_);
    if (loop_ != nullptr && on_change_) {
      loop_->post([fn = on_change_] { fn(); });
    }
  }

private:
  std::mutex mu_;
  core::Loop* loop_ = nullptr;
  std::function<void()> on_change_;
};

const char* state_name(client::ClientState s) {
  switch (s) {
    case client::ClientState::connecting:
      return "connecting";
    case client::ClientState::connected:
      return "connected";
    case client::ClientState::reconnecting:
      return "reconnecting";
    case client::ClientState::stopped:
      return "stopped";
  }
  return "stopped";
}

// ": why the connection closed", with the number for errors whose words do not hold it.
std::string closed_words(std::span<const roommate::log::LogField> fields) {
  using client::WsClose;
  auto why = WsClose::none;
  int detail = 0;
  for (const auto& f : fields) {
    if (const auto* i = std::get_if<std::int64_t>(&f.value)) {
      if (f.key == roommate::log::Field::reason) {
        why = static_cast<WsClose>(*i);
      } else if (f.key == roommate::log::Field::code) {
        detail = static_cast<int>(*i);
      }
    }
  }
  const auto words = client::close_text(why, detail);
  if (words.empty()) {
    return " by this device";
  }
  const bool told = detail == 0 || why == WsClose::upgrade_failed || why == WsClose::refused;
  return ": " + words + (told ? "" : " (code " + std::to_string(detail) + ')');
}

std::string log_line(roommate::log::Event e, std::span<const roommate::log::LogField> fields) {
  std::string s = roommate::app::event_text(e);
  if (e == roommate::log::Event::client_disconnected) {
    return s + closed_words(fields);
  }
  for (const auto& f : fields) {
    if (const auto* i = std::get_if<std::int64_t>(&f.value)) {
      if (f.key == roommate::log::Field::addr) {
        s += ' ' + core::Ipv4{static_cast<std::uint32_t>(*i)}.str();
      } else if (f.key == roommate::log::Field::code) {
        s += std::string(": ") + roommate::app::errc_text(static_cast<core::Errc>(*i));
      } else {
        s += std::string(" ") + roommate::app::field_name(f.key) + '=' + std::to_string(*i);
      }
    } else if (const auto* t = std::get_if<std::string_view>(&f.value)) {
      s += std::string(" ") + roommate::app::field_name(f.key) + '=' + std::string(*t);
    }
  }
  return s;
}

}

struct rm_tunnel {
  rm_callbacks cb{};
  std::shared_ptr<Flow> flow;
  std::shared_ptr<Watch> watch;
  std::unique_ptr<client::Client> client;
  bool reality = false;
};

extern "C" {

char* rm_profile_check(const char* profile_text, const char* ways, char** summary_json) {
  auto p = client::parse_profile(profile_text != nullptr ? profile_text : "");
  if (!p) {
    return dup(profile_error_text(p.error()));
  }
  if (ways != nullptr) {
    (void)client::use_ways(*p, ways);
  }
  if (summary_json != nullptr) {
    Json j;
    j.open('{').key("server").value(p->server()).key("port").num(p->port());
    j.key("way").value(client::way_name(p->chosen()));
    j.key("ways").open('[');
    for (const auto w : p->ways()) {
      j.item().value(client::way_name(w));
    }
    j.close(']');
    j.key("routing").value(p->routing == client::Routing::listed ? "listed" : "full");
    j.key("path").value(p->data_path == client::DataPath::packet ? "tunnel" : "streams");
    j.key("quic").boolean(p->websocket && p->websocket->quic_offered);
    if (p->offers) {
      j.key("offers").open('{').key("streams").boolean(p->offers->streams);
      j.key("everything").boolean(p->offers->everything).close('}');
    }
    j.key("services").open('[');
    for (const auto& s : p->services) {
      j.item().value(s);
    }
    j.close(']').close('}');
    *summary_json = dup(j.text());
  }
  return nullptr;
}

char* rm_import_link_parse(const char* link, char** error) {
  auto text = client::import_link::parse(link != nullptr ? link : "");
  if (!text) {
    set(error, "not a Roommate import link (it starts with " + std::string(client::import_link::prefix) + ")");
    return nullptr;
  }
  if (auto p = client::parse_profile(*text); !p) {
    set(error, profile_error_text(p.error()));
    return nullptr;
  }
  return dup(*text);
}

rm_tunnel* rm_tunnel_create(const char* profile_text, const rm_options* options, rm_callbacks callbacks, char** error) {
  auto p = client::parse_profile(profile_text != nullptr ? profile_text : "");
  if (!p) {
    set(error, profile_error_text(p.error()));
    return nullptr;
  }
  if (options != nullptr) {
    if (options->routing == RM_ROUTING_FULL) {
      p->routing = client::Routing::full;
    } else if (options->routing == RM_ROUTING_LISTED) {
      p->routing = client::Routing::listed;
    }
    if (options->path == RM_PATH_STREAMS) {
      p->data_path = client::DataPath::stream;
    } else if (options->path == RM_PATH_TUNNEL) {
      p->data_path = client::DataPath::packet;
    }
    if (options->ways != nullptr) {
      (void)client::use_ways(*p, options->ways);
    }
    if (options->no_quic != 0 && p->websocket) {
      p->websocket->quic = false;
    }
    if (options->way != nullptr) {
      if (auto w = client::way_from(options->way)) {
        const auto ways = p->ways();
        if (std::find(ways.begin(), ways.end(), *w) != ways.end()) {
          p->way = w;
        }
      }
    }
    if (options->has_services != 0) {
      p->services.clear();
      for (std::size_t i = 0; i < options->service_count; ++i) {
        if (options->services[i] != nullptr) {
          p->services.emplace_back(options->services[i]);
        }
      }
    }
  }
  auto settings = client::settings_from(*p);
  // The extension has no file system of the user's: a CA file cannot be read there.
  settings.ca_file.clear();
  if (options != nullptr && options->ask_seconds != 0) {
    settings.catalog_only = true;
    settings.time_limit_s = options->ask_seconds;
  }

  auto t = std::make_unique<rm_tunnel>();
  t->cb = callbacks;
  t->flow = std::make_shared<Flow>(callbacks);
  t->watch = std::make_shared<Watch>();
  t->reality = settings.reality.has_value();

  client::Platform platform;
  platform.flow = t->flow;
  platform.network = std::make_shared<Network>(callbacks);
  platform.watch = t->watch;
  // No SocketProtect: the extension's own sockets never go through its tunnel.

  client::ClientCallbacks cb;
  auto* raw = t.get();
  cb.on_status = [raw](const client::StatusInfo& s) {
    if (raw->cb.status == nullptr) {
      return;
    }
    Json j;
    j.open('{').key("state").value(state_name(s.state));
    j.key("address").value(s.address.value != 0 ? s.address.str() : "");
    const char* transport = s.transport == core::transport::Use::quic ? "quic" : (raw->reality ? "reality" : "ws");
    j.key("transport").value(transport);
    j.key("error").value(s.error == core::Errc::ok ? "" : roommate::app::errc_text(s.error));
    j.key("problem").value(client::close_text(s.closed, s.closed_detail)).key("attempt").num(s.attempt).close('}');
    raw->cb.status(raw->cb.context, j.text().c_str());
  };
  cb.on_catalog = [raw](const core::proto::CatalogReply& c) {
    if (raw->cb.catalog == nullptr) {
      return;
    }
    Json j;
    j.open('{').key("version").value(c.version).key("services").open('[');
    for (const auto& s : c.services) {
      j.item().open('{').key("id").value(s.id).key("name").value(s.name).key("selected").boolean(s.selected).close('}');
    }
    j.close(']').close('}');
    raw->cb.catalog(raw->cb.context, j.text().c_str());
  };
  cb.on_ways = [raw, used = *p](const core::proto::Ways& w) {
    if (raw->cb.ways != nullptr) {
      if (const auto text = client::learned_ways(w, used)) {
        raw->cb.ways(raw->cb.context, text->c_str());
      }
    }
  };
  cb.log = [raw](roommate::log::Level level, roommate::log::Event e, std::span<const roommate::log::LogField> fields) {
    if (raw->cb.log != nullptr) {
      raw->cb.log(raw->cb.context, static_cast<int>(level), log_line(e, fields).c_str());
    }
  };

  std::shared_ptr<core::TrafficShaping> shaping;
  if (p->chosen() == client::Way::reality && p->reality->shaping && settings.reality) {
    shaping = core::make_shaping_reality(core::shaping_params(settings.reality->public_key));
  }
  auto c = client::Client::create(std::move(settings), std::move(platform), std::move(cb), shaping);
  if (!c) {
    set(error, roommate::app::errc_text(c.error()));
    return nullptr;
  }
  t->client = std::move(*c);
  return t.release();
}

int rm_tunnel_run(rm_tunnel* t) {
  if (t == nullptr || !t->client) {
    return static_cast<int>(core::Errc::unsupported);
  }
  auto r = t->client->run();
  return r ? 0 : static_cast<int>(r.error());
}

void rm_tunnel_stop(rm_tunnel* t) {
  if (t != nullptr && t->client) {
    t->client->stop();
  }
}

void rm_tunnel_inbound(rm_tunnel* t, const rm_packet* packets, size_t count) {
  if (t != nullptr && packets != nullptr) {
    t->flow->inbound(packets, count);
  }
}

void rm_tunnel_select(rm_tunnel* t, const char* const* services, size_t count) {
  if (t == nullptr || !t->client) {
    return;
  }
  std::vector<std::string> v;
  for (std::size_t i = 0; i < count; ++i) {
    if (services[i] != nullptr) {
      v.emplace_back(services[i]);
    }
  }
  t->client->select(std::move(v));
}

void rm_tunnel_network_changed(rm_tunnel* t) {
  if (t != nullptr) {
    t->watch->changed();
  }
}

void rm_tunnel_woke(rm_tunnel* t) {
  if (t != nullptr) {
    t->client->woke();
  }
}

void rm_tunnel_free(rm_tunnel* t) { delete t; }

const char* rm_error_text(int code) {
  if (rm_error_is_login(code) != 0) {
    return "The server did not accept this profile. Your access was removed, or the import link is out of date. "
           "Ask whoever runs the server for a new link.";
  }
  return roommate::app::errc_text(static_cast<core::Errc>(code));
}

int rm_error_is_login(int code) { return code == static_cast<int>(core::Errc::auth_failed) ? 1 : 0; }

void rm_string_free(char* s) { std::free(s); }
}
