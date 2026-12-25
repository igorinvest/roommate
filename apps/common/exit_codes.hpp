#pragma once

namespace roommate::app {

// Exit codes of both programs, roommate and roommated.
constexpr int exit_ok = 0;
constexpr int exit_usage = 1;
constexpr int exit_config = 2;
constexpr int exit_auth = 3;
constexpr int exit_runtime = 4;
constexpr int exit_gave_up = 5;

}
