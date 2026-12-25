#pragma once

#include <cstdint>
#include <string>

#include "server/fronts/reality_probe.hpp"

namespace roommated {

struct CoverVerdict {
  bool reached = false;
  int warnings = 0;
  std::string report;
  roommate::server::TargetProfile profile;
};

CoverVerdict check_cover(const std::string& host, std::uint16_t port, const std::string& sni);

}
