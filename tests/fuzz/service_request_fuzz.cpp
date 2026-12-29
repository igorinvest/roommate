#include <cstddef>
#include <cstdint>
#include <string_view>

#include "protocol.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  (void)roommate::service::parse_request({reinterpret_cast<const char*>(data), size});
  return 0;
}
