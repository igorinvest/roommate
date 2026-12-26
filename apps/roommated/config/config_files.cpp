#define TOML_EXCEPTIONS 0
#include "config/config.hpp"

#include <set>

#include <toml++/toml.hpp>

#include "config/community_lists.hpp"
#include "core/base/base64.hpp"
#include "core/base/text.hpp"

// The files server.toml names: users.toml and catalog.toml.
namespace roommated {

namespace {

using roommate::core::Ipv4Prefix;

AppError err(const std::filesystem::path& file, std::string where, std::string what) {
  return AppError{file.string(), std::move(where), std::move(what)};
}

AppError syntax_error(const std::filesystem::path& path, const toml::parse_error& e) {
  return err(path, "line " + std::to_string(e.source().begin.line), std::string(e.description()));
}

std::expected<std::vector<User>, AppError> users_from(const toml::parse_result& parsed,
                                                      const std::filesystem::path& path) {
  if (!parsed) {
    return std::unexpected(syntax_error(path, parsed.error()));
  }
  std::vector<User> users;
  std::set<std::string> ids;
  std::set<std::string> tokens;
  auto* arr = parsed.table()["user"].as_array();
  if (arr == nullptr) {
    return users;
  }
  std::size_t i = 0;
  for (const auto& node : *arr) {
    const std::string where = "user[" + std::to_string(i++) + "]";
    const auto* u = node.as_table();
    if (u == nullptr) {
      return std::unexpected(err(path, where, "expected table"));
    }
    User user;
    user.id = (*u)["id"].value_or(std::string{});
    if (user.id.empty() || !ids.insert(user.id).second) {
      return std::unexpected(err(path, where + ".id", "missing or duplicate"));
    }
    auto secret = roommate::core::base64::decode((*u)["secret"].value_or(std::string{}));
    if (!secret || secret->size() != 32) {
      return std::unexpected(err(path, where + ".secret", "expected 32 bytes base64"));
    }
    user.secret = std::move(*secret);
    if (auto* toks = (*u)["tokens"].as_array()) {
      for (const auto& tok : *toks) {
        auto s = tok.value<std::string>();
        auto raw = s ? roommate::core::base64::decode(*s) : roommate::core::Result<std::vector<std::uint8_t>>{};
        if (!s || s->size() != 32 || !raw || !tokens.insert(*s).second) {
          return std::unexpected(err(path, where + ".tokens", "expected unique 32-character base64url tokens"));
        }
        user.tokens.push_back(*s);
      }
    }
    if (user.tokens.empty()) {
      return std::unexpected(err(path, where + ".tokens", "at least one token"));
    }
    user.enabled = (*u)["enabled"].value_or(true);
    users.push_back(std::move(user));
  }
  return users;
}

std::expected<CatalogFile, AppError> catalog_from(const toml::parse_result& parsed, const std::filesystem::path& path) {
  if (!parsed) {
    return std::unexpected(syntax_error(path, parsed.error()));
  }
  const toml::table& t = parsed.table();
  CatalogFile out;
  auto version = t["version"].value<std::string>();
  if (!version || version->empty()) {
    return std::unexpected(err(path, "version", "required"));
  }
  out.version = *version;
  std::set<std::string> ids;
  if (auto* arr = t["service"].as_array()) {
    for (std::size_t i = 0; i < arr->size(); ++i) {
      auto* st = arr->get(i)->as_table();
      const std::string where = "service[" + std::to_string(i) + "]";
      if (st == nullptr) {
        return std::unexpected(err(path, where, "expected table"));
      }
      CatalogFile::Service svc;
      svc.id = (*st)["id"].value_or(std::string{});
      if (svc.id.empty() || !ids.insert(svc.id).second) {
        return std::unexpected(err(path, where + ".id", "required and unique"));
      }
      svc.name = (*st)["name"].value_or(svc.id);
      svc.reviewed = (*st)["reviewed"].value_or(false);
      svc.selected = (*st)["default"].value_or(true);
      if (auto* a = (*st)["asn"].as_array()) {
        for (const auto& x : *a) {
          auto v = x.value<std::int64_t>();
          if (!v || *v <= 0 || *v > 4294967295LL) {
            return std::unexpected(err(path, where + ".asn", "expected network numbers"));
          }
          svc.asns.push_back(static_cast<std::uint32_t>(*v));
        }
      }
      if (auto v = (*st)["ranges_url"].value<std::string>()) {
        svc.ranges_urls.push_back(*v);
      } else if (auto* a = (*st)["ranges_url"].as_array()) {
        for (const auto& x : *a) {
          auto u = x.value<std::string>();
          if (!u) {
            return std::unexpected(err(path, where + ".ranges_url", "expected URLs"));
          }
          svc.ranges_urls.push_back(*u);
        }
      }
      for (const auto& u : svc.ranges_urls) {
        if (!u.starts_with("https://")) {
          return std::unexpected(err(path, where + ".ranges_url", "expected https:// URLs"));
        }
      }
      if (const auto list = (*st)["list"]) {
        svc.list = list.value_or(std::string{});
        if (!valid_list_id(svc.list)) {
          return std::unexpected(err(path, where + ".list", "expected the name of a community list"));
        }
      }
      if (auto* dl = (*st)["domains"].as_array()) {
        for (const auto& x : *dl) {
          auto v = x.value<std::string>();
          if (!v || v->empty()) {
            return std::unexpected(err(path, where + ".domains", "expected strings"));
          }
          svc.domains.push_back(roommate::core::ascii_lower(*v));
        }
      }
      if (auto* p = (*st)["prefixes"].as_array()) {
        for (const auto& x : *p) {
          auto v = x.value<std::string>();
          auto pre = v ? Ipv4Prefix::parse(*v) : std::nullopt;
          if (!pre) {
            return std::unexpected(err(path, where + ".prefixes", "expected address/len"));
          }
          svc.prefixes.push_back(*pre);
        }
      }
      out.services.push_back(std::move(svc));
    }
  }
  return out;
}

}

std::expected<std::vector<User>, AppError> load_users(const std::filesystem::path& path) {
  return users_from(toml::parse_file(path.string()), path);
}

std::expected<std::vector<User>, AppError> parse_users(std::string_view text, const std::filesystem::path& path) {
  return users_from(toml::parse(text, path.string()), path);
}

std::expected<CatalogFile, AppError> load_catalog(const std::filesystem::path& path) {
  return catalog_from(toml::parse_file(path.string()), path);
}

std::string catalog_problem(const DaemonConfig& cfg) {
  if (!cfg.listed()) {
    return {};
  }
  const auto catalog = load_catalog(cfg.catalog);
  if (!catalog) {
    return catalog.error().text();
  }
  if (!catalog->services.empty()) {
    return {};
  }
  return "No services are listed, so nothing goes through the VPN: add services to " + cfg.catalog.string() +
         " and run \"sudo roommated reload\", or set routing.mode to full to send everything.";
}

std::expected<CatalogFile, AppError> parse_catalog(std::string_view text, const std::filesystem::path& path) {
  return catalog_from(toml::parse(text, path.string()), path);
}

}
