#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "client/close_reason.hpp"
#include "core/base/errc.hpp"
#include "core/base/net.hpp"
#include "core/reality/reality.hpp"
#include "core/transport/transport.hpp"
#include "core/wire/capsule.hpp"
#include "core/wire/proto.hpp"
#include "log/log.hpp"

// What the client is told to do, and what it tells back.

namespace roommate::client {

enum class Routing : std::uint8_t { full, listed };

enum class ClientState : std::uint8_t { connecting = 1, connected = 2, reconnecting = 3, stopped = 4 };

struct StatusInfo {
  ClientState state = ClientState::connecting;
  core::Ipv4 address{};
  core::transport::Use transport = core::transport::Use::ws;
  core::Errc error = core::Errc::ok;
  // While reconnecting: why the last attempt failed, and how many have failed in a row.
  WsClose closed = WsClose::none;
  int closed_detail = 0;
  unsigned attempt = 0;
};

struct RealityOptions {
  core::reality::Key public_key{};
  core::reality::ShortId short_id{};
  std::uint64_t control_type = core::capsule::default_control_type;
};

struct ClientSettings {
  std::string server;
  std::uint16_t port = 443;
  std::string sni;
  std::string path = "/tunnel";
  std::string token;
  std::vector<std::uint8_t> secret;
  std::string ca_file;
  std::string pin;  // the WebSocket certificate's fingerprint; empty: checked like a browser does
  bool tls = true;
  bool use_server_dns = true;
  unsigned max_reconnects = 0;
  unsigned keepalive_min_s = 15;
  unsigned keepalive_max_s = 45;
  unsigned stats_interval_s = 0;
  std::uint64_t padding_type = core::capsule::default_padding_type;
  std::vector<core::capsule::IpRange> route_override;
  bool quic = true;
  Routing routing = Routing::full;
  std::vector<std::string> services;
  // Only sign in, read what the server offers, and leave: no tunnel and no change to the network.
  bool catalog_only = false;
  // End the run with gave_up after this long; 0 is no limit.
  unsigned time_limit_s = 0;
  std::optional<RealityOptions> reality;
  // Stream data path: TCP flows end on this machine and only their bytes go to the server, one
  // CONNECT stream each. Needs a server that offers streams; otherwise packets.
  bool stream_data = false;
};

struct ClientCallbacks {
  std::function<void(const StatusInfo&)> on_status;
  std::function<void(const core::proto::CatalogReply&)> on_catalog;
  // The ways in the server has now; comes after each login.
  std::function<void(const core::proto::Ways&)> on_ways;
  log::LogSink log;
};

}
