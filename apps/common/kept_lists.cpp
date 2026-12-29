#include "kept_lists.hpp"

#include <algorithm>
#include <system_error>
#include <variant>

#include "fs.hpp"
#include "tunnel_setup.hpp"

namespace roommate::app {

namespace proto = core::proto;

namespace {
constexpr const char* ending = ".list.json";
}

bool KeptLists::is_name(std::string_view server) {
  return !server.empty() && server.size() <= 64 && std::all_of(server.begin(), server.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
  });
}

std::filesystem::path KeptLists::file(const std::string& server) const { return folder_ / (server + ending); }

std::optional<proto::CatalogReply> KeptLists::read(const std::string& server) const {
  if (folder_.empty() || !is_name(server)) {
    return std::nullopt;
  }
  const auto text = read_file(file(server));
  if (!text) {
    return std::nullopt;
  }
  auto list = proto::decode(*text);
  if (!list || !std::holds_alternative<proto::CatalogReply>(*list)) {
    return std::nullopt;
  }
  return std::get<proto::CatalogReply>(std::move(*list));
}

void KeptLists::write(const std::string& server, const proto::CatalogReply& list) const {
  if (folder_.empty() || !is_name(server)) {
    return;
  }
  std::error_code ec;
  std::filesystem::create_directories(folder_, ec);
  const auto text = proto::encode(list);
  if (read_file(file(server)) != text) {
    (void)write_private_file(file(server), text);
  }
}

void KeptLists::forget(const std::string& server) const {
  if (std::error_code ec; !folder_.empty() && is_name(server)) {
    std::filesystem::remove(file(server), ec);
  }
}

void KeptLists::forget_others(const std::vector<std::string>& servers) const {
  if (folder_.empty()) {
    return;
  }
  std::error_code ec;
  std::vector<std::filesystem::path> others;
  for (const auto& entry : std::filesystem::directory_iterator(folder_, ec)) {
    const auto name = entry.path().filename().string();
    if (name.ends_with(ending) &&
        std::none_of(servers.begin(), servers.end(), [&name](const std::string& s) { return name == s + ending; })) {
      others.push_back(entry.path());
    }
  }
  for (const auto& path : others) {
    std::filesystem::remove(path, ec);
  }
}

client::ServerSetup server_setup(const client::Profile& profile, bool takes_over,
                                 std::optional<proto::CatalogReply> list) {
  client::ServerSetup out;
  out.settings = tunnel_settings(profile);
  out.shaping = tunnel_shaping(profile, out.settings);
  out.takes_over = takes_over;
  out.list = std::move(list);
  out.everything = profile.offers && profile.offers->everything;
  return out;
}

}
