#pragma once

#include "log/log.hpp"

namespace roommated {

enum class LogFormat { text, kv };

// text: "info: session resumed name=alice"; kv: "info: event=session_resumed name=alice".
roommate::log::LogSink make_log_sink(roommate::log::Level min, LogFormat format = LogFormat::text);
void log_line(roommate::log::Level level, const char* text);

}
