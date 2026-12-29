#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "core/base/net.hpp"
#include "core/base/ranges.hpp"
#include "core/wire/proto.hpp"

namespace roommate::client {

// What the client knows about one of several servers, for deciding what goes to it.
struct Offer {
  // The names and address ranges of the services that are on. Empty until the server has told, now or in an earlier
  // run.
  std::unordered_set<std::string> names;
  core::RangeSet ranges;
  // It carries every site and has no list.
  bool everything = false;

  bool lists(std::string_view name) const;
  bool covers(core::Ipv4 a) const { return everything || ranges.contains(a); }
};

// The names and ranges of the chosen services in a server's list; of those that the server turns on by itself when
// none are chosen.
Offer offer_from(const core::proto::CatalogReply& list, const std::vector<std::string>& services);

enum class Reach : std::uint8_t {
  waiting,  // not connected, and no attempt since has failed
  up,
  down,
};

// Which of several servers gets a site. They have an order, and the first one that has the site gets it. While that one
// is down, the next one that has the site takes over, unless it may not. What a server has is never sent around it:
// with no server left, the site cannot be reached.
class Order {
public:
  struct Server {
    Offer offer;
    Reach reach = Reach::waiting;
    bool takes_over = true;
  };

  struct Way {
    enum class Kind : std::uint8_t { direct, server, unreachable };
    Kind kind = Kind::direct;
    std::size_t server = 0;
    bool operator==(const Way&) const = default;
  };

  explicit Order(std::size_t count);

  Server& at(std::size_t server) { return servers_[server]; }
  const Server& at(std::size_t server) const { return servers_[server]; }
  std::size_t size() const noexcept { return servers_.size(); }

  // Every server once, the first in the order first. False, and no change, otherwise.
  bool arrange(std::vector<std::size_t> sequence);

  Way for_name(std::string_view name) const;
  Way for_address(core::Ipv4 a) const;

  // Whether the server is of use now: not when one before it carries everything and is not down.
  bool wanted(std::size_t server) const;

  // What must not go around the servers.
  core::RangeSet covered() const;

private:
  template <typename Has>
  Way choose(Has has) const;

  std::vector<Server> servers_;
  std::vector<std::size_t> sequence_;
};

}
