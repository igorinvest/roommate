#include "service/log.hpp"

#include <cstdio>
#include <mutex>
#include <string>

#include "messages.hpp"

namespace roommated {

namespace {

std::mutex out_mutex;

}

void log_line(roommate::log::Level level, const char* text) {
  std::lock_guard lock(out_mutex);
  std::fprintf(stderr, "%s: %s\n", roommate::app::level_name(level), text);
}

roommate::log::LogSink make_log_sink(roommate::log::Level min, LogFormat format) {
  return [min, format](roommate::log::Level level, roommate::log::Event e,
                       std::span<const roommate::log::LogField> fields) {
    if (level < min) {
      return;
    }
    std::string line = format == LogFormat::kv ? std::string("event=") + roommate::app::event_id(e)
                                               : std::string(roommate::app::event_text(e));
    for (const auto& f : fields) {
      line += ' ';
      line += roommate::app::field_name(f.key);
      line += '=';
      if (const auto* i = std::get_if<std::int64_t>(&f.value)) {
        line += std::to_string(*i);
      } else {
        line += std::get<std::string_view>(f.value);
      }
    }
    log_line(level, line.c_str());
  };
}

}
