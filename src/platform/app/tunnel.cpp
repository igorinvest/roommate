#include "platform/app/tunnel.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "client/client.hpp"
#include "client/connection/ws_client.hpp"
#include "client/profile/profile.hpp"
#include "client/servers/several_servers.hpp"
#include "core/base/ranges.hpp"
#include "kept_lists.hpp"
#include "messages.hpp"
#include "tunnel_setup.hpp"

#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include "platform/macos/dns.hpp"
#else
#include <arpa/inet.h>
#include <resolv.h>
#endif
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

std::vector<core::Ipv4> resolvers(const rm_callbacks& cb) {
  if (cb.system_dns != nullptr) {
    std::uint32_t found[8];
    const auto n = std::min(cb.system_dns(cb.context, found, std::size(found)), std::size(found));
    std::vector<core::Ipv4> out;
    for (std::size_t i = 0; i < n; ++i) {
      out.push_back(core::Ipv4{found[i]});
    }
    return out;
  }
#ifndef __APPLE__
  return {};
#elif TARGET_OS_OSX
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
    for (const auto& ip : resolvers(cb_)) {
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

roommate::app::TunnelChoices choices_from(const rm_options* options) {
  roommate::app::TunnelChoices c;
  if (options == nullptr) {
    return c;
  }
  if (options->routing == RM_ROUTING_FULL) {
    c.routing = client::Routing::full;
  } else if (options->routing == RM_ROUTING_LISTED) {
    c.routing = client::Routing::listed;
  }
  if (options->path == RM_PATH_STREAMS) {
    c.path = client::DataPath::stream;
  } else if (options->path == RM_PATH_TUNNEL) {
    c.path = client::DataPath::packet;
  }
  c.way = client::way_from(options->way != nullptr ? options->way : "");
  c.ways = options->ways != nullptr ? options->ways : "";
  c.quic = options->no_quic == 0;
  if (options->has_services != 0) {
    c.services.emplace();
    for (std::size_t i = 0; i < options->service_count; ++i) {
      if (options->services[i] != nullptr) {
        c.services->emplace_back(options->services[i]);
      }
    }
  }
  return c;
}

std::vector<std::string> texts(const char* const* list, std::size_t count) {
  std::vector<std::string> out;
  for (std::size_t i = 0; i < count; ++i) {
    if (list[i] != nullptr) {
      out.emplace_back(list[i]);
    }
  }
  return out;
}

std::string status_json(const client::StatusInfo& s, std::string_view transport) {
  Json j;
  j.open('{').key("state").value(state_name(s.state));
  j.key("address").value(s.address.value != 0 ? s.address.str() : "");
  j.key("transport").value(transport);
  j.key("error").value(s.error == core::Errc::ok ? "" : roommate::app::errc_text(s.error));
  j.key("problem").value(client::close_text(s.closed, s.closed_detail)).key("attempt").num(s.attempt).close('}');
  return j.text();
}

std::string catalog_json(const core::proto::CatalogReply& c) {
  Json j;
  j.open('{').key("version").value(c.version).key("services").open('[');
  for (const auto& s : c.services) {
    j.item().open('{').key("id").value(s.id).key("name").value(s.name).key("selected").boolean(s.selected).close('}');
  }
  j.close(']').close('}');
  return j.text();
}

void log_line(const rm_callbacks& cb, const std::string& start, roommate::log::Level level, roommate::log::Event e,
              std::span<const roommate::log::LogField> fields) {
  if (cb.log != nullptr) {
    cb.log(cb.context, static_cast<int>(level), (start + roommate::app::tunnel_log_line(e, fields)).c_str());
  }
}

// One of the servers that are on.
struct Used {
  std::string id;
  client::Profile profile;
  bool takes_over = true;
  bool reality = false;
};

}

struct rm_tunnel {
  rm_callbacks cb{};
  rm_server_callbacks server_cb{};
  std::shared_ptr<Flow> flow;
  std::shared_ptr<Watch> watch;
  // One of these.
  std::unique_ptr<client::Client> client;
  std::unique_ptr<client::SeveralServers> several;
  bool reality = false;
  std::vector<Used> used;
  roommate::app::KeptLists lists{{}};

  std::optional<std::size_t> number(const char* id) const {
    for (std::size_t i = 0; id != nullptr && i < used.size(); ++i) {
      if (used[i].id == id) {
        return i;
      }
    }
    return std::nullopt;
  }

  void tell_status(std::size_t i, const client::StatusInfo& s) const {
    if (server_cb.status != nullptr) {
      const auto text = status_json(s, roommate::app::transport_name(s, used[i].reality));
      server_cb.status(cb.context, used[i].id.c_str(), text.c_str());
    }
  }
  void tell_list(std::size_t i, const core::proto::CatalogReply& list) const {
    lists.write(used[i].id, list);
    if (server_cb.catalog != nullptr) {
      server_cb.catalog(cb.context, used[i].id.c_str(), catalog_json(list).c_str());
    }
  }
  void tell_ways(std::size_t i, const core::proto::Ways& ways) const {
    if (server_cb.ways != nullptr) {
      if (const auto text = client::learned_ways(ways, used[i].profile)) {
        server_cb.ways(cb.context, used[i].id.c_str(), text->c_str());
      }
    }
  }
};

namespace {

client::Platform platform_for(rm_tunnel& t) {
  t.flow = std::make_shared<Flow>(t.cb);
  t.watch = std::make_shared<Watch>();
  client::Platform platform;
  platform.flow = t.flow;
  platform.network = std::make_shared<Network>(t.cb);
  platform.watch = t.watch;
  // No SocketProtect: the sockets of Apple's extension never go through its tunnel, and the Android app leaves
  // itself out of its own.
  return platform;
}

rm_tunnel* finished(std::unique_ptr<rm_tunnel> t, core::Errc failed, char** error) {
  if (failed != core::Errc::ok) {
    set(error, roommate::app::errc_text(failed));
    return nullptr;
  }
  return t.release();
}

}

extern "C" {

char* rm_profile_check(const char* profile_text, const char* ways, char** summary_json) {
  auto p = client::parse_profile(profile_text != nullptr ? profile_text : "");
  if (!p) {
    return dup(roommate::app::profile_error_text(p.error()));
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
  auto text = roommate::app::profile_from_link(link != nullptr ? link : "");
  if (!text) {
    set(error, text.error());
    return nullptr;
  }
  return dup(*text);
}

rm_tunnel* rm_tunnel_create(const char* profile_text, const rm_options* options, rm_callbacks callbacks, char** error) {
  auto p = client::parse_profile(profile_text != nullptr ? profile_text : "");
  if (!p) {
    set(error, roommate::app::profile_error_text(p.error()));
    return nullptr;
  }
  roommate::app::apply_choices(*p, choices_from(options));
  auto settings = roommate::app::tunnel_settings(*p);
  if (options != nullptr && options->ask_seconds != 0) {
    settings.catalog_only = true;
    settings.time_limit_s = options->ask_seconds;
  }

  auto t = std::make_unique<rm_tunnel>();
  t->cb = callbacks;
  t->reality = settings.reality.has_value();
  auto platform = platform_for(*t);

  client::ClientCallbacks cb;
  auto* raw = t.get();
  cb.on_status = [raw](const client::StatusInfo& s) {
    if (raw->cb.status != nullptr) {
      raw->cb.status(raw->cb.context, status_json(s, roommate::app::transport_name(s, raw->reality)).c_str());
    }
  };
  cb.on_catalog = [raw](const core::proto::CatalogReply& c) {
    if (raw->cb.catalog != nullptr) {
      raw->cb.catalog(raw->cb.context, catalog_json(c).c_str());
    }
  };
  cb.on_ways = [raw, used = *p](const core::proto::Ways& w) {
    if (raw->cb.ways != nullptr) {
      if (const auto text = client::learned_ways(w, used)) {
        raw->cb.ways(raw->cb.context, text->c_str());
      }
    }
  };
  cb.log = [raw](roommate::log::Level level, roommate::log::Event e, std::span<const roommate::log::LogField> fields) {
    log_line(raw->cb, "", level, e, fields);
  };

  auto shaping = roommate::app::tunnel_shaping(*p, settings);
  auto c = client::Client::create(std::move(settings), std::move(platform), std::move(cb), shaping);
  if (c) {
    t->client = std::move(*c);
  }
  return finished(std::move(t), c ? core::Errc::ok : c.error(), error);
}

rm_tunnel* rm_tunnel_create_several(const rm_server* servers, size_t count, const char* lists_folder,
                                    rm_callbacks callbacks, rm_server_callbacks server_callbacks, char** error) {
  auto t = std::make_unique<rm_tunnel>();
  t->cb = callbacks;
  t->server_cb = server_callbacks;
  t->lists = roommate::app::KeptLists(lists_folder != nullptr ? lists_folder : "");
  std::vector<std::string> known;
  for (std::size_t i = 0; i < count; ++i) {
    const auto& s = servers[i];
    if (s.id == nullptr || !roommate::app::KeptLists::is_name(s.id) ||
        std::find(known.begin(), known.end(), s.id) != known.end()) {
      set(error, "a server has no name of its own");
      return nullptr;
    }
    known.emplace_back(s.id);
    if (s.on == 0) {
      continue;
    }
    auto p = client::parse_profile(s.profile != nullptr ? s.profile : "");
    if (!p) {
      set(error, roommate::app::profile_error_text(p.error()));
      return nullptr;
    }
    roommate::app::apply_choices(*p, choices_from(&s.options));
    t->used.push_back({s.id, std::move(*p), s.takes_over != 0, false});
  }
  if (t->used.empty() || t->used.size() > RM_MOST_SERVERS) {
    set(error, t->used.empty() ? "no server is on" : "too many servers are on");
    return nullptr;
  }
  t->lists.forget_others(known);

  std::vector<client::ServerSetup> setups;
  for (auto& u : t->used) {
    setups.push_back(roommate::app::server_setup(u.profile, u.takes_over, t->lists.read(u.id)));
    u.reality = setups.back().settings.reality.has_value();
  }
  auto platform = platform_for(*t);
  auto* raw = t.get();
  const auto all_status = [raw](const client::StatusInfo& s, const char* transport) {
    if (raw->cb.status != nullptr) {
      raw->cb.status(raw->cb.context, status_json(s, transport).c_str());
    }
  };
  if (setups.size() == 1) {
    client::ClientCallbacks cb;
    cb.on_status = [raw, all_status](const client::StatusInfo& s) {
      raw->tell_status(0, s);
      all_status(s, roommate::app::transport_name(s, raw->used[0].reality));
    };
    cb.on_catalog = [raw](const core::proto::CatalogReply& list) { raw->tell_list(0, list); };
    cb.on_ways = [raw](const core::proto::Ways& ways) { raw->tell_ways(0, ways); };
    cb.log = [raw](roommate::log::Level level, roommate::log::Event e, std::span<const roommate::log::LogField> f) {
      log_line(raw->cb, "", level, e, f);
    };
    auto c = client::Client::create(std::move(setups[0].settings), std::move(platform), std::move(cb),
                                    std::move(setups[0].shaping));
    if (c) {
      t->client = std::move(*c);
    }
    return finished(std::move(t), c ? core::Errc::ok : c.error(), error);
  }
  client::SeveralCallbacks cb;
  cb.on_status = [all_status](const client::StatusInfo& s) { all_status(s, ""); };
  cb.on_server = [raw](std::size_t i, const client::StatusInfo& s) { raw->tell_status(i, s); };
  cb.on_list = [raw](std::size_t i, const core::proto::CatalogReply& list) { raw->tell_list(i, list); };
  cb.on_ways = [raw](std::size_t i, const core::proto::Ways& ways) { raw->tell_ways(i, ways); };
  cb.log = [raw](std::size_t i, roommate::log::Level level, roommate::log::Event e,
                 std::span<const roommate::log::LogField> f) {
    log_line(raw->cb, raw->used[i].profile.server() + ": ", level, e, f);
  };
  auto c = client::SeveralServers::create(std::move(setups), std::move(platform), std::move(cb));
  if (c) {
    t->several = std::move(*c);
  }
  return finished(std::move(t), c ? core::Errc::ok : c.error(), error);
}

int rm_tunnel_run(rm_tunnel* t) {
  if (t == nullptr) {
    return static_cast<int>(core::Errc::unsupported);
  }
  auto r = t->several ? t->several->run() : t->client->run();
  return r ? 0 : static_cast<int>(r.error());
}

void rm_tunnel_stop(rm_tunnel* t) {
  if (t != nullptr) {
    t->several ? t->several->stop() : t->client->stop();
  }
}

void rm_tunnel_inbound(rm_tunnel* t, const rm_packet* packets, size_t count) {
  if (t != nullptr && packets != nullptr) {
    t->flow->inbound(packets, count);
  }
}

void rm_tunnel_select(rm_tunnel* t, const char* const* services, size_t count) {
  if (t != nullptr && t->client) {
    t->client->select(texts(services, count));
  }
}

void rm_tunnel_select_on(rm_tunnel* t, const char* server, const char* const* services, size_t count) {
  if (const auto i = t != nullptr ? t->number(server) : std::nullopt) {
    t->several ? t->several->select(*i, texts(services, count)) : t->client->select(texts(services, count));
  }
}

void rm_tunnel_arrange(rm_tunnel* t, const char* const* servers, const int* takes_over, size_t count) {
  if (t == nullptr || !t->several) {
    return;
  }
  std::vector<std::size_t> sequence;
  std::vector<bool> over(t->used.size(), true);
  for (std::size_t i = 0; i < count; ++i) {
    if (const auto n = t->number(servers[i])) {
      sequence.push_back(*n);
      over[*n] = takes_over[i] != 0;
    }
  }
  t->several->arrange(std::move(sequence), std::move(over));  // ignored unless it names each one once
}

void rm_tunnel_network_changed(rm_tunnel* t) {
  if (t != nullptr) {
    t->watch->changed();
  }
}

void rm_tunnel_woke(rm_tunnel* t) {
  if (t != nullptr) {
    t->several ? t->several->woke() : t->client->woke();
  }
}

void rm_tunnel_free(rm_tunnel* t) { delete t; }

const char* rm_error_text(int code) { return roommate::app::tunnel_end_text(static_cast<core::Errc>(code)); }

int rm_error_is_login(int code) { return code == static_cast<int>(core::Errc::auth_failed) ? 1 : 0; }

void rm_string_free(char* s) { std::free(s); }
}
