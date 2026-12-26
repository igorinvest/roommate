#include "messages.hpp"

namespace roommate::app {

using core::Errc;
using log::Event;
using log::Field;
using log::Level;

const char* event_text(Event e) {
  switch (e) {
    case Event::server_started:
      return "server started";
    case Event::server_stopped:
      return "server stopped";
    case Event::tun_opened:
      return "tunnel interface ready";
    case Event::tun_read_error:
      return "tunnel read error";
    case Event::tun_write_error:
      return "tunnel write error";
    case Event::setup_failed:
      return "setup failed";
    case Event::packet_dropped:
      return "packet dropped";
    case Event::session_started:
      return "session started";
    case Event::session_ended:
      return "session ended";
    case Event::session_resumed:
      return "session resumed";
    case Event::login_rejected:
      return "login rejected";
    case Event::transport_switched:
      return "transport switched";
    case Event::quic_rejected:
      return "quic rejected";
    case Event::pool_exhausted:
      return "address pool exhausted";
    case Event::policy_prefix_rejected:
      return "catalog prefix larger than /16 skipped";
    case Event::reality_relayed:
      return "connection relayed to cover site";
    case Event::reality_accepted:
      return "REALITY client accepted";
    case Event::reality_upstream_failed:
      return "cover site unreachable";
    case Event::reality_mirrored:
      return "cover site parameters copied";
    case Event::server_stats:
      return "stats";
    case Event::congestion_unavailable:
      return "TCP congestion control not available, using the system default";
    case Event::stream_refused:
      return "stream refused";
    case Event::certificate_reloaded:
      return "certificate reloaded";
    case Event::certificate_reload_failed:
      return "certificate reload failed; still using the previous one";
    case Event::session_revoked:
      return "session closed: user removed or disabled";
    case Event::device_limit:
      return "device refused: the user has too many connected";
    case Event::certificate_ends:
      return "the server's certificate ends soon and has not been renewed; browsers will then refuse it";
    case Event::client_connecting:
      return "connecting";
    case Event::client_connected:
      return "connected";
    case Event::client_disconnected:
      return "disconnected";
    case Event::client_reconnecting:
      return "reconnecting";
    case Event::client_gave_up:
      return "gave up";
    case Event::client_auth_rejected:
      return "authentication rejected";
    case Event::client_network_changed:
      return "network changed";
    case Event::client_transport:
      return "transport";
    case Event::client_platform_error:
      return "system error";
    case Event::client_catalog:
      return "catalog";
    case Event::client_dns_changed:
      return "other names now go to this network's DNS server";
    case Event::client_dns_unknown:
      return "this network's DNS server is not known; other names still go to the last one";
    case Event::client_stats:
      return "stats";
  }
  return "unknown event";
}

const char* event_id(Event e) {
  switch (e) {
    case Event::server_started:
      return "server_started";
    case Event::server_stopped:
      return "server_stopped";
    case Event::tun_opened:
      return "tun_opened";
    case Event::tun_read_error:
      return "tun_read_error";
    case Event::tun_write_error:
      return "tun_write_error";
    case Event::setup_failed:
      return "setup_failed";
    case Event::packet_dropped:
      return "packet_dropped";
    case Event::session_started:
      return "session_started";
    case Event::session_ended:
      return "session_ended";
    case Event::session_resumed:
      return "session_resumed";
    case Event::login_rejected:
      return "login_rejected";
    case Event::transport_switched:
      return "transport_switched";
    case Event::quic_rejected:
      return "quic_rejected";
    case Event::pool_exhausted:
      return "pool_exhausted";
    case Event::policy_prefix_rejected:
      return "policy_prefix_rejected";
    case Event::reality_relayed:
      return "reality_relayed";
    case Event::reality_accepted:
      return "reality_accepted";
    case Event::reality_upstream_failed:
      return "reality_upstream_failed";
    case Event::reality_mirrored:
      return "reality_mirrored";
    case Event::server_stats:
      return "server_stats";
    case Event::congestion_unavailable:
      return "congestion_unavailable";
    case Event::stream_refused:
      return "stream_refused";
    case Event::certificate_reloaded:
      return "certificate_reloaded";
    case Event::certificate_reload_failed:
      return "certificate_reload_failed";
    case Event::session_revoked:
      return "session_revoked";
    case Event::device_limit:
      return "device_limit";
    case Event::certificate_ends:
      return "certificate_ends";
    case Event::client_connecting:
      return "client_connecting";
    case Event::client_connected:
      return "client_connected";
    case Event::client_disconnected:
      return "client_disconnected";
    case Event::client_reconnecting:
      return "client_reconnecting";
    case Event::client_gave_up:
      return "client_gave_up";
    case Event::client_auth_rejected:
      return "client_auth_rejected";
    case Event::client_network_changed:
      return "client_network_changed";
    case Event::client_transport:
      return "client_transport";
    case Event::client_platform_error:
      return "client_platform_error";
    case Event::client_catalog:
      return "client_catalog";
    case Event::client_dns_changed:
      return "client_dns_changed";
    case Event::client_dns_unknown:
      return "client_dns_unknown";
    case Event::client_stats:
      return "client_stats";
  }
  return "unknown";
}

const char* field_name(Field f) {
  switch (f) {
    case Field::code:
      return "code";
    case Field::name:
      return "name";
    case Field::count:
      return "count";
    case Field::bytes:
      return "bytes";
    case Field::padding:
      return "padding";
    case Field::bytes_in:
      return "bytes_in";
    case Field::bytes_out:
      return "bytes_out";
    case Field::sessions:
      return "sessions";
    case Field::reconnects:
      return "reconnects";
    case Field::dropped:
      return "dropped";
    case Field::memory_kb:
      return "memory_kb";
    case Field::accepted:
      return "accepted";
    case Field::relayed:
      return "relayed";
    case Field::rejected:
      return "rejected";
    case Field::streams:
      return "streams";
    case Field::streams_refused:
      return "streams_refused";
    case Field::days:
      return "days";
    case Field::addr:
      return "addr";
    case Field::port:
      return "port";
    case Field::session:
      return "session";
    case Field::transport:
      return "transport";
    case Field::reason:
      return "reason";
    case Field::mtu:
      return "mtu";
    case Field::attempt:
      return "attempt";
    case Field::delay_ms:
      return "delay_ms";
  }
  return "field";
}

const char* errc_text(Errc e) {
  switch (e) {
    case Errc::ok:
      return "no error";
    case Errc::loop_init:
      return "cannot start the event loop";
    case Errc::async_init:
      return "cannot set up a wake-up handle";
    case Errc::timer_init:
      return "cannot create a timer";
    case Errc::poll_init:
      return "cannot watch the tunnel interface";
    case Errc::closed:
      return "the connection was closed";
    case Errc::truncated:
      return "the data was cut short";
    case Errc::malformed:
      return "the data is malformed";
    case Errc::too_large:
      return "the data is too large";
    case Errc::unsupported:
      return "not supported";
    case Errc::invalid_argument:
      return "invalid settings";
    case Errc::auth_failed:
      return "authentication failed";
    case Errc::expired:
      return "expired";
    case Errc::replayed:
      return "replayed";
    case Errc::gave_up:
      return "gave up";
    case Errc::rejected:
      return "rejected";
    case Errc::io:
      return "input or output failed";
    case Errc::tun_open:
      return "cannot open the tunnel interface (are you root?)";
    case Errc::socket:
      return "cannot open the network port (in use, or not allowed?)";
    case Errc::tls:
      return "TLS failed (certificate or key files?)";
    case Errc::quic:
      return "QUIC failed";
  }
  return "unknown error";
}

const char* level_name(Level l) {
  switch (l) {
    case Level::debug:
      return "debug";
    case Level::info:
      return "info";
    case Level::warn:
      return "warn";
    case Level::error:
      return "error";
  }
  return "?";
}

}
