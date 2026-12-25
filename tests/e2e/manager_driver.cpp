// Drives the server manager for the e2e suites: requests from stdin, one per line, events to stdout.
//
//   manager_driver <data-dir> <device-name>
//
// The device key is a P-256 key in <data-dir>/device.pem (made on first use), signed with BoringSSL
// the way the app signs with the Secure Enclave. A line starting with '?' is a query, answered at
// once; any other line is sent, and the driver waits (up to 60 s) for its answer before reading on.
// In a line, $pending and $server stand for the last "pending" and the last added server's "id".

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/nid.h>
#include <openssl/pem.h>
#include <openssl/sha.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <string>

#include "manager/manager.hpp"

namespace {

using namespace roommate::manager;

EC_KEY* load_or_make(const std::filesystem::path& file) {
  if (FILE* f = std::fopen(file.c_str(), "r")) {
    EC_KEY* k = PEM_read_ECPrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    return k;
  }
  EC_KEY* k = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
  if (!k || !EC_KEY_generate_key(k)) {
    return nullptr;
  }
  if (FILE* f = std::fopen(file.c_str(), "w")) {
    PEM_write_ECPrivateKey(f, k, nullptr, nullptr, 0, nullptr, nullptr);
    std::fclose(f);
  }
  return k;
}

std::string field(const std::string& json, const std::string& name) {
  const auto key = "\"" + name + "\":\"";
  const auto p = json.find(key);
  if (p == std::string::npos) {
    return {};
  }
  const auto s = p + key.size();
  return json.substr(s, json.find('"', s) - s);
}

void replace_all(std::string& s, const std::string& from, const std::string& to) {
  for (std::size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) {
    s.replace(p, from.size(), to);
  }
}

}

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: manager_driver <data-dir> <device-name>\n";
    return 2;
  }
  const std::filesystem::path dir = argv[1];
  std::filesystem::create_directories(dir);
  EC_KEY* key = load_or_make(dir / "device.pem");
  if (!key) {
    std::cerr << "no device key\n";
    return 1;
  }

  std::mutex m;
  std::condition_variable cv;
  std::map<std::string, std::string> replies;
  std::map<std::string, std::string> secrets;

  Host h;
  h.event = [&](std::string_view json) {
    std::lock_guard l(m);
    std::cout << json << std::endl;
    if (json.starts_with("{\"id\":")) {
      const auto end = json.find(',');
      replies[std::string(json.substr(6, end - 6))] = std::string(json);
      cv.notify_all();
    }
  };
  h.device_key = [key]() -> std::optional<std::array<std::uint8_t, 65>> {
    std::array<std::uint8_t, 65> p{};
    if (EC_POINT_point2oct(EC_KEY_get0_group(key), EC_KEY_get0_public_key(key), POINT_CONVERSION_UNCOMPRESSED, p.data(),
                           p.size(), nullptr) != p.size()) {
      return std::nullopt;
    }
    return p;
  };
  h.device_sign = [key](std::string_view data) -> std::optional<std::string> {
    std::uint8_t digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), digest);
    std::string der(ECDSA_size(key), '\0');
    unsigned len = 0;
    if (!ECDSA_sign(0, digest, sizeof digest, reinterpret_cast<std::uint8_t*>(der.data()), &len, key)) {
      return std::nullopt;
    }
    der.resize(len);
    return der;
  };
  h.secret_put = [&](const std::string& n, std::string_view d) {
    std::lock_guard l(m);
    secrets[n] = std::string(d);
    return true;
  };
  h.secret_get = [&](const std::string& n) -> std::optional<std::string> {
    std::lock_guard l(m);
    auto it = secrets.find(n);
    return it == secrets.end() ? std::nullopt : std::optional(it->second);
  };
  h.secret_delete = [&](const std::string& n) {
    std::lock_guard l(m);
    secrets.erase(n);
  };

  int failed = 0;
  {
    Manager manager(dir, argv[2], std::move(h));
    std::string pending;
    std::string server;
    std::uint64_t next = 1;
    for (std::string line; std::getline(std::cin, line);) {
      if (line.empty() || line.front() == '#') {
        continue;
      }
      replace_all(line, "$pending", pending);
      replace_all(line, "$server", server);
      if (line.front() == '?') {
        const auto out = manager.query(line.substr(1));
        std::lock_guard l(m);
        std::cout << out << std::endl;
        continue;
      }
      const auto id = std::to_string(next++);
      line.insert(1, "\"id\":" + id + ",");
      manager.send(line);
      std::unique_lock l(m);
      if (!cv.wait_for(l, std::chrono::seconds(60), [&] { return replies.contains(id); })) {
        std::cout << "{\"driver\":\"no answer to " << id << "\"}" << std::endl;
        ++failed;
        continue;
      }
      const auto& r = replies[id];
      if (auto p = field(r, "pending"); !p.empty()) {
        pending = p;
      }
      if (r.starts_with("{\"id\":" + id + ",\"result\":{\"id\":\"")) {
        server = field(r.substr(10), "id");
      }
    }
  }
  EC_KEY_free(key);
  return failed == 0 ? 0 : 1;
}
