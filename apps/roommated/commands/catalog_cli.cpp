#include "commands/catalog_cli.hpp"

#include <cstdio>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

#include "commands/catalog_edit.hpp"
#include "commands/catalog_refresh.hpp"
#include "commands/json_out.hpp"
#include "config/config.hpp"
#include "config/ranges.hpp"
#include "exit_codes.hpp"

namespace roommated {

namespace catalog_docs {

int catalog_usage() {
  std::fprintf(stderr,
               "usage: roommated [-c CONFIG] catalog list\n"
               "       roommated [-c CONFIG] catalog add NAME ADDRESS... [--list LIST]   (ADDRESS -: read them from stdin)\n"
               "       roommated [-c CONFIG] catalog remove ID\n"
               "       roommated [-c CONFIG] catalog refresh [--accept]\n"
               "Each takes --json: one JSON object on stdout, for programs.\n");
  return roommate::app::exit_usage;
}

using roommate::admin::CatalogDoc;

int catalog_list(const DaemonConfig& cfg, bool as_json) {
  if (std::error_code ec; !std::filesystem::exists(cfg.catalog, ec)) {
    if (as_json) {
      json::print(CatalogDoc{});
    } else {
      std::fprintf(stderr, "no catalog at %s\n", cfg.catalog.c_str());
    }
    return roommate::app::exit_ok;
  }
  auto catalog = load_catalog(cfg.catalog);
  if (!catalog) {
    return as_json ? json::fail(catalog.error(), roommate::app::exit_config)
                   : (roommate::app::report(catalog.error()), roommate::app::exit_config);
  }
  const auto ranges = load_ranges(cfg.ranges).value_or(RangesFile{});
  CatalogDoc doc{catalog->version, {}};
  for (const auto& svc : catalog->services) {
    const auto r = ranges.find(svc.id);
    doc.services.push_back(service_doc(svc, r != ranges.end() ? &r->second : nullptr));
  }
  if (as_json) {
    json::print(doc);
    return roommate::app::exit_ok;
  }
  for (const auto& d : doc.services) {
    std::printf("%s\t%s\t%s\t%zu domains, %zu prefixes%s%s\n", d.id.c_str(), d.name.c_str(),
                d.fallback ? "default" : "optional", d.domains.size(), d.prefixes,
                d.downloads ? (", " + std::to_string(d.ranges) + " downloaded ranges").c_str() : "",
                d.list.empty() ? "" : (", follows the community list " + d.list).c_str());
  }
  return roommate::app::exit_ok;
}

}

int catalog_command(const std::filesystem::path& config_path, int argc, char** argv) {
  using namespace catalog_docs;
  const bool as_json = json::take_flag(argc, argv);
  if (argc >= 3 && std::string_view(argv[0]) == "add") {
    std::string addresses;
    std::string list;
    for (int i = 2; i < argc; ++i) {
      if (std::string_view(argv[i]) != "--list") {
        addresses += std::string(argv[i]) + " ";
      } else if (++i < argc && list.empty()) {
        list = argv[i];
      } else {
        return catalog_usage();
      }
    }
    // A command line has a limit; a long list comes this way.
    if (addresses == "- ") {
      addresses.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    }
    return catalog_add_command(config_path, argv[1], addresses, list, as_json);
  }
  if (argc == 2 && std::string_view(argv[0]) == "remove") {
    return catalog_remove_command(config_path, argv[1], as_json);
  }
  if (argc < 1 || (std::string_view(argv[0]) != "refresh" && std::string_view(argv[0]) != "list")) {
    return catalog_usage();
  }
  const bool list = std::string_view(argv[0]) == "list";
  bool accept = false;
  for (int i = 1; i < argc; ++i) {
    if (!list && std::string_view(argv[i]) == "--accept") {
      accept = true;
    } else {
      return catalog_usage();
    }
  }
  auto loaded = load_sources_config(config_path);
  if (!loaded) {
    if (as_json) {
      return json::fail(loaded.error(), roommate::app::exit_config);
    }
    roommate::app::report(loaded.error());
    return roommate::app::exit_config;
  }
  const DaemonConfig& cfg = *loaded;
  if (list) {
    return catalog_list(cfg, as_json);
  }
  return catalog_refresh_command(cfg, accept, as_json);
}

}
