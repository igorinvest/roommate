#include <cstdlib>
#include <cstring>
#include <string>

#include "manager/manager.h"
#include "manager/manager.hpp"

struct rm_manager {
  std::unique_ptr<roommate::manager::Manager> m;
};

namespace {

char* copy(const std::string& s) {
  auto* out = static_cast<char*>(std::malloc(s.size() + 1));
  if (out != nullptr) {
    std::memcpy(out, s.c_str(), s.size() + 1);
  }
  return out;
}

}

extern "C" {

rm_manager* rm_manager_create(const char* data_dir, const char* device_name, rm_manager_host h, char** error) {
  using namespace roommate::manager;
  if (data_dir == nullptr || data_dir[0] == '\0') {
    if (error != nullptr) {
      *error = copy("no folder for the server list");
    }
    return nullptr;
  }
  Host host;
  host.event = [h](std::string_view json) {
    if (h.event != nullptr) {
      const std::string s(json);
      h.event(h.context, s.c_str());
    }
  };
  host.device_key = [h]() -> std::optional<std::array<std::uint8_t, 65>> {
    std::array<std::uint8_t, 65> point{};
    if (h.device_key_public == nullptr || h.device_key_public(h.context, point.data()) != 0) {
      return std::nullopt;
    }
    return point;
  };
  host.device_sign = [h](std::string_view data) -> std::optional<std::string> {
    std::uint8_t der[160];
    std::size_t len = sizeof der;
    if (h.device_key_sign == nullptr ||
        h.device_key_sign(h.context, reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), der, &len) != 0 ||
        len > sizeof der) {
      return std::nullopt;
    }
    return std::string(reinterpret_cast<const char*>(der), len);
  };
  host.secret_put = [h](const std::string& name, std::string_view data) {
    return h.secret_put != nullptr &&
           h.secret_put(h.context, name.c_str(), reinterpret_cast<const std::uint8_t*>(data.data()), data.size()) == 0;
  };
  host.secret_get = [h](const std::string& name) -> std::optional<std::string> {
    std::size_t len = 0;
    if (h.secret_get == nullptr || h.secret_get(h.context, name.c_str(), nullptr, &len) != 0) {
      return std::nullopt;
    }
    std::string out(len, '\0');
    if (h.secret_get(h.context, name.c_str(), reinterpret_cast<std::uint8_t*>(out.data()), &len) != 0) {
      return std::nullopt;
    }
    out.resize(len);
    return out;
  };
  host.secret_delete = [h](const std::string& name) {
    if (h.secret_delete != nullptr) {
      h.secret_delete(h.context, name.c_str());
    }
  };
  return new rm_manager{
      std::make_unique<Manager>(data_dir, device_name != nullptr ? device_name : "", std::move(host))};
}

char* rm_manager_query(rm_manager* m, const char* request_json) {
  return copy(m->m->query(request_json != nullptr ? request_json : ""));
}

void rm_manager_send(rm_manager* m, const char* request_json) {
  m->m->send(request_json != nullptr ? request_json : "");
}

void rm_manager_free(rm_manager* m) { delete m; }

void rm_manager_string_free(char* s) { std::free(s); }
}
