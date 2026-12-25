#include "platform/common/state_file.hpp"

#include <fstream>

#include <sys/stat.h>

namespace roommate::platform {

void StateFile::add(const std::string& line) {
  std::filesystem::create_directories(path_.parent_path());
  std::ofstream f(path_, std::ios::app);
  f << line << '\n';
  f.flush();
  ::chmod(path_.c_str(), 0600);
}

void StateFile::remove(const std::string& line) {
  auto keep = lines();
  std::erase_if(keep, [&](const std::string& l) { return l == line || l.empty(); });
  if (keep.empty()) {
    clear();
    return;
  }
  std::ofstream out(path_, std::ios::trunc);
  for (const auto& l : keep) {
    out << l << '\n';
  }
}

std::vector<std::string> StateFile::lines() const {
  std::vector<std::string> out;
  std::ifstream in(path_);
  for (std::string l; std::getline(in, l);) {
    out.push_back(std::move(l));
  }
  return out;
}

void StateFile::clear() {
  std::error_code ec;
  std::filesystem::remove(path_, ec);
}

}
