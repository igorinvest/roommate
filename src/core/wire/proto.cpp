#include "core/wire/proto.hpp"

#include <glaze/glaze.hpp>

namespace roommate::core::proto {

struct Envelope {
  std::string type;
};

namespace {

constexpr glz::opts read_opts{.null_terminated = false, .error_on_unknown_keys = false};

template <typename T>
constexpr std::string_view name_of() {
  if constexpr (std::is_same_v<T, Connect>) {
    return "connect";
  } else if constexpr (std::is_same_v<T, Challenge>) {
    return "challenge";
  } else if constexpr (std::is_same_v<T, Auth>) {
    return "auth";
  } else if constexpr (std::is_same_v<T, SessionInfo>) {
    return "session";
  } else if constexpr (std::is_same_v<T, UdpOffer>) {
    return "udp_offer";
  } else if constexpr (std::is_same_v<T, SwitchTransport>) {
    return "switch_transport";
  } else if constexpr (std::is_same_v<T, Ping>) {
    return "ping";
  } else if constexpr (std::is_same_v<T, Pong>) {
    return "pong";
  } else if constexpr (std::is_same_v<T, RouteCatalog>) {
    return "route_catalog";
  } else if constexpr (std::is_same_v<T, CatalogRequest>) {
    return "catalog_request";
  } else if constexpr (std::is_same_v<T, CatalogReply>) {
    return "catalog";
  } else if constexpr (std::is_same_v<T, RouteSelect>) {
    return "route_select";
  } else if constexpr (std::is_same_v<T, Ways>) {
    return "ways";
  } else {
    return "error";
  }
}

template <typename T>
Result<Message> read_as(std::string_view json) {
  T v{};
  if (glz::read<read_opts>(v, json)) {
    return fail(Errc::malformed);
  }
  return Message(std::move(v));
}

template <typename T>
std::string write_tagged(const T& v) {
  std::string body;
  (void)glz::write_json(v, body);
  std::string out = "{\"type\":\"";
  out += name_of<T>();
  out += '"';
  if (body.size() > 2) {
    out += ',';
    out.append(body, 1, body.size() - 1);
  } else {
    out += '}';
  }
  return out;
}

}

std::string encode(const Message& m) {
  return std::visit([](const auto& v) { return write_tagged(v); }, m);
}

Result<Message> decode(std::string_view json) {
  Envelope env;
  if (glz::read<read_opts>(env, json)) {
    return fail(Errc::malformed);
  }
  const auto& t = env.type;
  if (t == "connect") {
    return read_as<Connect>(json);
  }
  if (t == "challenge") {
    return read_as<Challenge>(json);
  }
  if (t == "auth") {
    return read_as<Auth>(json);
  }
  if (t == "session") {
    return read_as<SessionInfo>(json);
  }
  if (t == "udp_offer") {
    return read_as<UdpOffer>(json);
  }
  if (t == "switch_transport") {
    return read_as<SwitchTransport>(json);
  }
  if (t == "ping") {
    return read_as<Ping>(json);
  }
  if (t == "pong") {
    return read_as<Pong>(json);
  }
  if (t == "error") {
    return read_as<ErrorMessage>(json);
  }
  if (t == "route_catalog") {
    return read_as<RouteCatalog>(json);
  }
  if (t == "catalog_request") {
    return read_as<CatalogRequest>(json);
  }
  if (t == "catalog") {
    return read_as<CatalogReply>(json);
  }
  if (t == "route_select") {
    return read_as<RouteSelect>(json);
  }
  if (t == "ways") {
    return read_as<Ways>(json);
  }
  return fail(Errc::malformed);
}

std::string relay_sites_json(const RelaySites& sites) {
  std::string out;
  (void)glz::write_json(sites, out);
  return out;
}

}
