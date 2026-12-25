#pragma once

#include "manager/messages.hpp"

namespace roommate::manager {

// What the app shows about a server: its record, and what the server last said.

// Takes the record's part over into the view, and works out what follows from both.
void show_record(ServerView& v, const ServerRecord& r);
void show_status(ServerView& v, const admin::StatusDoc& s);
void show_error(ServerView& v, const ManagerError& e);
void show(ServerView& v, const Got<admin::StatusDoc>& s);

}
