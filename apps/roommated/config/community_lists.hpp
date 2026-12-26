#pragma once

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace roommated {

// Whether this can be the name of a list, such as "spotify" or "geolocation-!cn".
bool valid_list_id(std::string_view id);

// The sites of one list in the domain-list-community project's file (dlc.dat_plain.yml), sorted. Names below
// another one in the list are left out, since subdomains are included. The error is for people.
// The app reads the same file (CommunityLists.swift); both must find the same sites.
std::expected<std::vector<std::string>, std::string> community_sites(std::string_view file, std::string_view id);

// The share of `before` that is missing in `after`.
double missing_share(const std::vector<std::string>& before, const std::vector<std::string>& after);

}
