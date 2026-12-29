#include "saved_profile.hpp"

#include <glaze/glaze.hpp>

#include "fs.hpp"

namespace roommate::service {

namespace wire {

struct SavedFile {
  std::string profile;
  std::optional<std::string> routing;
  std::optional<std::string> path;
  std::optional<std::string> way;
  std::string ways;
  bool quic = true;
  std::optional<std::vector<std::string>> services;
  std::vector<SavedProfile::Offered> catalog;
  bool start_with_computer = false;
};

}

namespace {

constexpr glz::opts read_opts{.null_terminated = false, .error_on_unknown_keys = false};

}

std::optional<SavedProfile> ProfileStore::load() const {
  const auto text = app::read_file(path_);
  wire::SavedFile in;
  if (!text || glz::read<read_opts>(in, std::string_view(*text)) || !client::parse_profile(in.profile)) {
    return std::nullopt;
  }
  SavedProfile out;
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
  out.start_with_computer = in.start_with_computer;
  return out;
}

bool ProfileStore::save(const SavedProfile& p) const {
  wire::SavedFile out;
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
  out.start_with_computer = p.start_with_computer;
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
  return !ec;
}

}
