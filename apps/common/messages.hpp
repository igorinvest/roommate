#pragma once

#include "core/base/errc.hpp"
#include "log/log.hpp"

namespace roommate::app {

// Words for people. The switches have no default case, so the compiler names any new value that
// has no text yet.
const char* event_text(log::Event e);
// Stable names for scripts and log searches: they do not change when the text above is reworded.
const char* event_id(log::Event e);
const char* field_name(log::Field f);
const char* errc_text(core::Errc e);
const char* level_name(log::Level l);

}
