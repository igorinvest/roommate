#pragma once

#include <optional>
#include <string>

#include "app_error.hpp"
#include "config/config.hpp"

namespace roommated {

// Why the relay cannot run with this configuration on this machine; nothing: it can. Browsers check its certificate
// like any website's, so it needs a domain and a certificate for it from a public authority.
std::optional<AppError> relay_problem(const DaemonConfig& cfg);

// Checks the same and fills in the relay's key, making it first when there is none.
std::optional<AppError> prepare_relay(DaemonConfig& cfg);

}
