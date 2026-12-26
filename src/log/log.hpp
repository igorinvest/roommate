#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

namespace roommate::log {

enum class Level : std::uint8_t { debug = 0, info = 1, warn = 2, error = 3 };

enum class Event : std::uint16_t {
  server_started = 1,
  server_stopped = 2,
  tun_opened = 3,
  tun_read_error = 4,
  tun_write_error = 5,
  setup_failed = 8,
  packet_dropped = 9,
  session_started = 20,
  session_ended = 21,
  session_resumed = 22,
  login_rejected = 23,
  transport_switched = 24,
  quic_rejected = 25,
  pool_exhausted = 26,
  policy_prefix_rejected = 27,
  reality_relayed = 28,
  reality_accepted = 29,
  reality_upstream_failed = 30,
  reality_mirrored = 31,
  server_stats = 32,
  congestion_unavailable = 33,
  stream_refused = 34,
  certificate_reloaded = 35,
  certificate_reload_failed = 36,
  session_revoked = 37,
  device_limit = 38,
  certificate_ends = 39,
  client_connecting = 40,
  client_connected = 41,
  client_disconnected = 42,
  client_reconnecting = 43,
  client_gave_up = 44,
  client_auth_rejected = 45,
  client_network_changed = 46,
  client_transport = 47,
  client_platform_error = 48,
  client_catalog = 49,
  client_stats = 50,
  client_dns_changed = 51,
  client_dns_unknown = 52,
};

enum class Field : std::uint8_t {
  code = 1,
  name = 2,
  count = 3,
  bytes = 4,
  addr = 5,
  port = 6,
  session = 8,
  transport = 9,
  reason = 10,
  mtu = 11,
  attempt = 12,
  delay_ms = 13,
  padding = 14,
  bytes_in = 15,
  bytes_out = 16,
  sessions = 17,
  reconnects = 18,
  dropped = 19,
  memory_kb = 20,
  accepted = 21,
  relayed = 22,
  rejected = 23,
  streams = 24,
  streams_refused = 25,
  days = 26,
};

struct LogField {
  Field key;
  std::variant<std::int64_t, std::string_view> value;

  template <typename T>
    requires std::is_integral_v<T> || std::is_enum_v<T>
  LogField(Field k, T number) : key(k), value(static_cast<std::int64_t>(number)) {}
  LogField(Field k, std::string_view text) : key(k), value(text) {}
};

using LogSink = std::function<void(Level, Event, std::span<const LogField>)>;

}
