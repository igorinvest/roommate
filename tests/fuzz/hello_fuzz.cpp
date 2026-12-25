#include <cstddef>
#include <cstdint>
#include <span>

#include "core/reality/hello.hpp"
#include "core/reality/reality.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  namespace hello = roommate::core::hello;
  namespace reality = roommate::core::reality;
  const auto p = hello::parse(std::span(data, size));
  if (p.status == hello::Status::ok) {
    if (p.consumed > size || p.hello.session_id.size() > 32 || p.hello.sni.size() > 255) {
      __builtin_trap();
    }
    if (p.hello.x25519) {
      static const auto key = reality::generate_key();
      if (auto s = reality::derive(key.priv, *p.hello.x25519, *p.hello.x25519)) {
        (void)reality::open(*s, *p.hello.x25519, p.hello.session_id);
      }
    }
  }
  return 0;
}
