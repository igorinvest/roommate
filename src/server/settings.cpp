#include "server/settings.hpp"

namespace roommate::server {

namespace {

bool same_address(const core::Endpoint& a, const core::Endpoint& b) {
  const bool overlap = a.addr.value == 0 || b.addr.value == 0 || a.addr == b.addr;
  return a.port == b.port && overlap;
}

std::optional<SettingsProblem> check_websocket(const ServerSettings& settings) {
  const auto& ws = *settings.websocket;
  if (ws.path.empty() || ws.path[0] != '/') {
    return SettingsProblem::websocket_path;
  }
  if (ws.tls && !ws.unix_path.empty()) {
    return SettingsProblem::websocket_tls_on_unix_socket;
  }
  if (settings.reality && ws.unix_path.empty() && same_address(ws.listen, settings.reality->listen)) {
    return SettingsProblem::websocket_and_reality_share_a_port;
  }
  return std::nullopt;
}

}

std::optional<SettingsProblem> check(const ServerSettings& settings) {
  if (settings.tun_name.empty() || settings.tun_name.size() > 15) {
    return SettingsProblem::tun_name;
  }
  if (settings.pool.len < 8 || settings.pool.len > 30) {
    return SettingsProblem::pool;
  }
  if (settings.mtu < 576 || settings.mtu > 9000) {
    return SettingsProblem::mtu;
  }
  if (settings.ipv6 && settings.mtu < min_mtu6) {
    return SettingsProblem::mtu_for_ipv6;
  }
  if (settings.websocket) {
    if (auto problem = check_websocket(settings)) {
      return problem;
    }
  }
  if (settings.relay && settings.reality && same_address(settings.relay->listen, settings.reality->listen)) {
    return SettingsProblem::relay_and_reality_share_a_port;
  }
  if (settings.fake_range.len < 8 || settings.fake_range.len > 24) {
    return SettingsProblem::fake_range;
  }
  if (settings.fake_range.contains(settings.pool.network()) || settings.pool.contains(settings.fake_range.network())) {
    return SettingsProblem::fake_range_overlaps_pool;
  }
  if (!settings.websocket && !settings.reality) {
    return SettingsProblem::no_way_in;
  }
  return std::nullopt;
}

}
