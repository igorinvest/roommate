#include <cstddef>
#include <cstdint>
#include <string_view>

#include "core/wire/proto.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  auto m = roommate::core::proto::decode(std::string_view(reinterpret_cast<const char*>(data), size));
  if (m) {
    (void)roommate::core::proto::encode(*m);
  }
  return 0;
}
