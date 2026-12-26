#include "machine/relay.hpp"

#include <algorithm>
#include <filesystem>

#include "core/base/base64.hpp"
#include "core/base/crypto.hpp"
#include "core/base/text.hpp"
#include "core/wire/auth.hpp"
#include "fs.hpp"
#include "machine/certificate.hpp"

namespace roommated {

std::optional<AppError> relay_problem(const DaemonConfig& cfg) {
  if (cfg.domain.empty()) {
    return AppError{"", "websocket.domain", "required for the relay: browsers connect to it by name"};
  }
  if (cfg.server.dns.empty() && !cfg.server.resolver) {
    return AppError{"", "tunnel.dns", "required for the relay: it looks up the names of sites"};
  }
  const auto& files = cfg.server.relay->tls;
  if (files.cert_file == cfg.own_certificate) {
    return AppError{"", "websocket.certificate",
                    "the relay needs a certificate from a public authority, such as Let's Encrypt, not one made by "
                    "Roommate"};
  }
  const auto cert = roommate::app::read_file(files.cert_file);
  const auto key = roommate::app::read_file(files.key_file);
  if (!cert || !key) {
    return AppError{cert ? files.key_file : files.cert_file, "", "the relay cannot read its certificate and key"};
  }
  if (const auto wrong = check_cert_pair(*cert, *key, cfg.domain); !wrong.empty()) {
    return AppError{files.cert_file, "", "the relay cannot use it: " + wrong};
  }
  const auto pin = pin_for(files.cert_file);
  if (!pin) {
    return pin.error();
  }
  if (!pin->empty()) {
    return AppError{files.cert_file, "",
                    "the relay cannot use it: no public authority vouches for it, so browsers would refuse it"};
  }
  return std::nullopt;
}

std::optional<AppError> prepare_relay(DaemonConfig& cfg) {
  if (auto problem = relay_problem(cfg)) {
    return problem;
  }
  const auto file = cfg.relay_key();
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) {
    const auto fresh = roommate::core::crypto::random_array<32>();
    if (auto problem = store_once(file, roommate::core::base64::encode(fresh) + "\n")) {
      return problem;
    }
  }
  auto& relay = *cfg.server.relay;
  const auto text = roommate::app::read_file(file);
  const auto key = roommate::core::base64::decode(text ? roommate::core::trim(*text) : std::string_view());
  if (!text || !key || key->size() != relay.key.size()) {
    return AppError{file.string(), "", "the relay's key cannot be read"};
  }
  std::copy(key->begin(), key->end(), relay.key.begin());
  relay.sign_in_host = roommate::core::auth::relay_sign_in_host(relay.key, cfg.domain);
  return std::nullopt;
}

}
