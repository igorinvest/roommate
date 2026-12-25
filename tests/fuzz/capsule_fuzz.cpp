#include <cstddef>
#include <cstdint>
#include <span>

#include "core/wire/capsule.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  namespace cap = roommate::core::capsule;
  (void)cap::for_each(std::span(data, size), [](cap::View v) -> roommate::core::Status {
    switch (v.type) {
      case 0:
        (void)cap::decode_datagram_payload(v.value);
        break;
      case 1:
        (void)cap::decode_address_assign(v.value);
        break;
      case 3:
        (void)cap::decode_route_advertisement(v.value);
        break;
      default:
        break;
    }
    return {};
  });
  return 0;
}
