#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"
#include "core/base/ranges.hpp"
#include "core/base/varint.hpp"

namespace roommate::core::capsule {

enum class Type : std::uint64_t {
  datagram = 0x00,
  address_assign = 0x01,
  address_request = 0x02,
  route_advertisement = 0x03,
};

inline constexpr std::uint64_t default_padding_type = 0x2b7e5ad1;
inline constexpr std::uint64_t default_control_type = 0x2b7e5ad3;
inline constexpr std::size_t max_capsule_value = 65535 + 64;
// What a client takes from its server in one message. It is kept in memory until all of it has come, so
// there must be some limit; the list of services and its address ranges are the long ones.
inline constexpr std::size_t max_from_server = 1024 * 1024 + 4096;

struct IpAddress {
  std::uint8_t version = 4;
  std::array<std::uint8_t, 16> bytes{};

  static IpAddress v4(Ipv4 a) noexcept;
  std::size_t size() const noexcept { return version == 4 ? 4 : 16; }
  Ipv4 as_v4() const noexcept;
  friend bool operator==(const IpAddress&, const IpAddress&) = default;
  friend auto operator<=>(const IpAddress&, const IpAddress&) = default;
};

struct AssignedAddress {
  std::uint64_t request_id = 0;
  IpAddress addr;
  std::uint8_t prefix_len = 32;
  friend bool operator==(const AssignedAddress&, const AssignedAddress&) = default;
};

struct IpRange {
  IpAddress start;
  IpAddress end;
  std::uint8_t protocol = 0;
  friend bool operator==(const IpRange&, const IpRange&) = default;
};

struct View {
  std::uint64_t type;
  std::span<const std::uint8_t> value;
};

template <typename F>
Status for_each(std::span<const std::uint8_t> msg, F&& f) {
  std::size_t off = 0;
  while (off < msg.size()) {
    auto t = varint::decode(msg.subspan(off));
    if (!t) {
      return fail(Errc::malformed);
    }
    off += t->size;
    auto l = varint::decode(msg.subspan(off));
    if (!l) {
      return fail(Errc::malformed);
    }
    off += l->size;
    if (l->value > msg.size() - off) {
      return fail(Errc::malformed);
    }
    const auto len = static_cast<std::size_t>(l->value);
    if (auto s = f(View{t->value, msg.subspan(off, len)}); !s) {
      return s;
    }
    off += len;
  }
  return {};
}

Status validate(std::span<const std::uint8_t> msg);

class StreamReader {
public:
  explicit StreamReader(std::size_t max_value) : max_value_(max_value) {}

  template <typename F>
  Status feed(std::span<const std::uint8_t> in, F&& f) {
    buf_.insert(buf_.end(), in.begin(), in.end());
    std::size_t off = 0;
    Status st{};
    while (st) {
      auto r = next(std::span(buf_).subspan(off));
      if (!r) {
        st = fail(r.error());
        break;
      }
      if (r->size == 0) {
        break;
      }
      st = f(r->view, std::span(buf_).subspan(off, r->size));
      off += r->size;
    }
    buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(off));
    return st;
  }

  std::size_t buffered() const noexcept { return buf_.size(); }

private:
  struct Next {
    View view;
    std::size_t size;
  };
  Result<Next> next(std::span<const std::uint8_t> b) const;

  std::size_t max_value_;
  std::vector<std::uint8_t> buf_;
};

void append_header(std::vector<std::uint8_t>& out, std::uint64_t type, std::size_t value_len);
void append_datagram(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> packet);
void append_datagram_payload(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> packet);
void append_address_assign(std::vector<std::uint8_t>& out, std::span<const AssignedAddress> addrs);
void append_route_advertisement(std::vector<std::uint8_t>& out, std::span<const IpRange> ranges);
void append_padding(std::vector<std::uint8_t>& out, std::uint64_t type, std::size_t value_len);

std::size_t datagram_size(std::size_t packet_len) noexcept;

Result<std::span<const std::uint8_t>> decode_datagram_payload(std::span<const std::uint8_t> value);
Result<std::vector<AssignedAddress>> decode_address_assign(std::span<const std::uint8_t> value);
Result<std::vector<IpRange>> decode_route_advertisement(std::span<const std::uint8_t> value);

std::vector<IpRange> to_ip_ranges(const RangeSet& s);
RangeSet from_ip_ranges(std::span<const IpRange> r);

}
