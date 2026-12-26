#pragma once

#include <memory>
#include <mutex>

#include "config/config.hpp"
#include "server/platform.hpp"

namespace roommated {

class FilePolicy final : public roommate::server::DestinationPolicy {
public:
  void replace(const CatalogFile& file) {
    auto c = std::make_shared<roommate::server::Catalog>();
    c->version = file.version;
    for (const auto& s : file.services) {
      c->services.push_back(s);  // only what the server needs of it
    }
    std::lock_guard lock(mutex_);
    catalog_ = std::move(c);
  }

  std::shared_ptr<const roommate::server::Catalog> catalog() override {
    std::lock_guard lock(mutex_);
    return catalog_;
  }

private:
  std::mutex mutex_;
  std::shared_ptr<const roommate::server::Catalog> catalog_;
};

}
