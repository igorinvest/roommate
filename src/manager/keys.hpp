#pragma once

// Keys as SSH writes them: fingerprints, the device key's public half, signatures, and the lines of
// ~/.ssh/authorized_keys.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace roommate::manager {

// "SHA256:" and the hash in base64 without padding, as ssh-keygen -l shows it.
std::string fingerprint_of_hash(std::span<const std::uint8_t> sha256);
// The same for a public key blob (the base64 part of a key line, decoded).
std::string fingerprint_of_blob(std::string_view blob);

// The device key (ECDSA P-256 in the Secure Enclave or the Keychain): its public point, 65 bytes
// (0x04, x, y), as SSH puts it on the wire.
std::string p256_blob(std::span<const std::uint8_t, 65> point);
// A platform's ECDSA signature (DER, as Security.framework gives it) as SSH puts it on the wire:
// mpint r, mpint s. Nothing when it is not a DER ECDSA signature.
std::optional<std::string> ssh_ecdsa_signature(std::span<const std::uint8_t> der);

// "ecdsa-sha2-nistp256 AAAA... comment"
std::string public_line(std::string_view blob, std::string_view comment);

// What Roommate writes after its keys in authorized_keys: "roommate-app <device> <YYYY-MM-DD>".
inline constexpr std::string_view app_label = "roommate-app";
std::string app_key_comment(std::string_view device, std::string_view date);
// The line for a key that may run only roommated commands (docs/server.md, "A limited key").
std::string limited_line(std::string_view public_line);

struct KeyLine {
  std::string text;
  // Empty for comments, blank lines and lines that hold no key.
  std::string blob;
  std::string type;
  std::string options;
  std::string comment;

  bool is_app() const { return comment.starts_with(app_label); }
  bool is_limited() const { return options.find("remote\"") != std::string::npos; }
};

std::vector<KeyLine> parse_authorized_keys(std::string_view text);
std::string render_authorized_keys(const std::vector<KeyLine>& lines);

}
