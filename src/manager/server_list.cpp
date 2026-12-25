#include "manager/server_list.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "manager/answers.hpp"
#include "manager/server_view.hpp"

namespace roommate::manager {

ServerList::ServerList(std::filesystem::path file) : file_(std::move(file)) {
  std::ifstream in(file_);
  std::stringstream text;
  text << in.rdbuf();
  Book book;
  if (!text.str().empty() && !glz::read<lenient>(book, text.str())) {
    records_ = std::move(book.servers);
  }
  for (const auto& r : records_) {
    show_record(views_[r.id], r);
  }
}

std::vector<ServerRecord>::iterator ServerList::position(const std::string& id) {
  return std::find_if(records_.begin(), records_.end(), [&](const ServerRecord& r) { return r.id == id; });
}

// A new file takes the old one's place, so a crash never leaves half a list.
void ServerList::save() const {
  std::error_code ec;
  std::filesystem::create_directories(file_.parent_path(), ec);
  const auto next = file_.string() + ".new";
  {
    std::ofstream out(next, std::ios::trunc);
    out << to_json(Book{records_});
  }
  std::filesystem::rename(next, file_, ec);
}

std::optional<ServerRecord> ServerList::find(const std::string& id) const {
  std::lock_guard lock(mutex_);
  const auto it = std::find_if(records_.begin(), records_.end(), [&](const ServerRecord& r) { return r.id == id; });
  return it != records_.end() ? std::optional(*it) : std::nullopt;
}

std::vector<ServerRecord> ServerList::all() const {
  std::lock_guard lock(mutex_);
  return records_;
}

std::string ServerList::json() const {
  std::lock_guard lock(mutex_);
  ServersEvent e;
  for (const auto& r : records_) {
    e.servers.push_back(views_.at(r.id));
  }
  return to_json(e);
}

std::string ServerList::link_address(const std::string& id) const {
  std::lock_guard lock(mutex_);
  const auto it = views_.find(id);
  return it != views_.end() ? it->second.link_address : std::string();
}

ServerView ServerList::add(const ServerRecord& r, ServerView v) {
  std::lock_guard lock(mutex_);
  show_record(v, r);
  records_.push_back(r);
  views_[r.id] = v;
  save();
  return v;
}

void ServerList::update(const ServerRecord& r) {
  std::lock_guard lock(mutex_);
  const auto it = position(r.id);
  if (it == records_.end()) {
    return;
  }
  *it = r;
  show_record(views_[r.id], r);
  save();
}

void ServerList::remove(const std::string& id) {
  std::lock_guard lock(mutex_);
  std::erase_if(records_, [&](const ServerRecord& r) { return r.id == id; });
  views_.erase(id);
  save();
}

void ServerList::move(const std::string& id, int to) {
  std::lock_guard lock(mutex_);
  const auto it = position(id);
  if (it == records_.end()) {
    return;
  }
  const auto moved = *it;
  records_.erase(it);
  const auto place = std::clamp<std::ptrdiff_t>(to, 0, static_cast<std::ptrdiff_t>(records_.size()));
  records_.insert(records_.begin() + place, moved);
  save();
}

void ServerList::change_view(const ServerRecord& r, const std::function<void(ServerView&)>& change) {
  std::lock_guard lock(mutex_);
  // Another thread may have removed the server meanwhile.
  if (const auto it = views_.find(r.id); it != views_.end()) {
    change(it->second);
    show_record(it->second, r);
  }
}

}
