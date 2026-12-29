#include "saved_profile.hpp"

#include <algorithm>
#include <glaze/glaze.hpp>

#include "fs.hpp"
#include "kept_lists.hpp"

namespace roommate::service {

namespace wire {

struct Server {
  std::string id;
  bool on = true;
  bool takes_over = true;
  std::string profile;
  std::optional<std::string> routing;
  std::optional<std::string> path;
  std::optional<std::string> way;
  std::string ways;
  bool quic = true;
  std::optional<std::vector<std::string>> services;
  std::vector<SavedServer::Offered> catalog;
};

struct SavedFile {
  std::vector<Server> servers;
  bool start_with_computer = false;
};

}

namespace {

constexpr glz::opts read_opts{.null_terminated = false, .error_on_unknown_keys = false};

SavedServer from_wire(wire::Server in) {
  SavedServer out;
  out.id = std::move(in.id);
  out.on = in.on;
  out.takes_over = in.takes_over;
  out.profile = std::move(in.profile);
  if (in.routing) {
    out.choices.routing = *in.routing == "full" ? client::Routing::full : client::Routing::listed;
  }
  if (in.path) {
    out.choices.path = *in.path == "tunnel" ? client::DataPath::packet : client::DataPath::stream;
  }
  if (in.way) {
    out.choices.way = client::way_from(*in.way);
  }
  out.choices.ways = std::move(in.ways);
  out.choices.quic = in.quic;
  out.choices.services = std::move(in.services);
  out.catalog = std::move(in.catalog);
  return out;
}

wire::Server to_wire(const SavedServer& p) {
  wire::Server out;
  out.id = p.id;
  out.on = p.on;
  out.takes_over = p.takes_over;
  out.profile = p.profile;
  if (p.choices.routing) {
    out.routing = *p.choices.routing == client::Routing::full ? "full" : "listed";
  }
  if (p.choices.path) {
    out.path = *p.choices.path == client::DataPath::packet ? "tunnel" : "streams";
  }
  if (p.choices.way) {
    out.way = client::way_name(*p.choices.way);
  }
  out.ways = p.choices.ways;
  out.quic = p.choices.quic;
  out.services = p.choices.services;
  out.catalog = p.catalog;
  return out;
}

}

Saved ProfileStore::load() const {
  const auto text = app::read_file(path_);
  wire::SavedFile in;
  if (!text || glz::read<read_opts>(in, std::string_view(*text))) {
    return {};
  }
  Saved out;
  out.start_with_computer = in.start_with_computer;
  for (auto& s : in.servers) {
    const bool repeated =
        std::any_of(out.servers.begin(), out.servers.end(), [&s](const SavedServer& each) { return each.id == s.id; });
    if (app::KeptLists::is_name(s.id) && !repeated && client::parse_profile(s.profile)) {
      out.servers.push_back(from_wire(std::move(s)));
    }
  }
  return out;
}

bool ProfileStore::save(const Saved& all) const {
  wire::SavedFile out;
  out.start_with_computer = all.start_with_computer;
  for (const auto& s : all.servers) {
    out.servers.push_back(to_wire(s));
  }
  std::string text;
  if (glz::write_json(out, text)) {
    return false;
  }
  std::error_code ec;
  std::filesystem::create_directories(path_.parent_path(), ec);
  return app::write_private_file(path_, text);
}

bool ProfileStore::remove() const {
  std::error_code ec;
  std::filesystem::remove(path_, ec);
  const bool gone = !ec;
  app::KeptLists(lists()).forget_others({});
  return gone;
}

}
