#include "core/wire/capsule.hpp"

#include <algorithm>

#include "core/base/crypto.hpp"

namespace roommate::core::capsule {

namespace {

void put_varint(std::vector<std::uint8_t>& out, std::uint64_t v) {
  std::array<std::uint8_t, 8> b{};
  auto n = varint::encode(v, b);
  out.insert(out.end(), b.begin(), b.begin() + static_cast<std::ptrdiff_t>(*n));
}

void put_addr(std::vector<std::uint8_t>& out, const IpAddress& a) {
  out.insert(out.end(), a.bytes.begin(), a.bytes.begin() + static_cast<std::ptrdiff_t>(a.size()));
}

class Reader {
public:
  explicit Reader(std::span<const std::uint8_t> in) : in_(in) {}
  bool empty() const noexcept { return in_.empty(); }

  Result<std::uint64_t> varint() {
    auto d = varint::decode(in_);
    if (!d) {
      return fail(Errc::malformed);
    }
    in_ = in_.subspan(d->size);
    return d->value;
  }

  Result<std::uint8_t> u8() {
    if (in_.empty()) {
      return fail(Errc::malformed);
    }
    auto v = in_[0];
    in_ = in_.subspan(1);
    return v;
  }

  Result<IpAddress> addr(std::uint8_t version) {
    IpAddress a;
    a.version = version;
    if (in_.size() < a.size()) {
      return fail(Errc::malformed);
    }
    std::copy_n(in_.begin(), a.size(), a.bytes.begin());
    in_ = in_.subspan(a.size());
    return a;
  }

private:
  std::span<const std::uint8_t> in_;
};

bool valid_version(std::uint8_t v) { return v == 4 || v == 6; }

}

IpAddress IpAddress::v4(Ipv4 a) noexcept {
  IpAddress r;
  r.version = 4;
  auto b = a.bytes();
  std::copy(b.begin(), b.end(), r.bytes.begin());
  return r;
}

Ipv4 IpAddress::as_v4() const noexcept {
  return Ipv4{(std::uint32_t{bytes[0]} << 24) | (std::uint32_t{bytes[1]} << 16) | (std::uint32_t{bytes[2]} << 8) |
              bytes[3]};
}

Status validate(std::span<const std::uint8_t> msg) {
  return for_each(msg, [](View) -> Status { return {}; });
}

void append_header(std::vector<std::uint8_t>& out, std::uint64_t type, std::size_t value_len) {
  put_varint(out, type);
  put_varint(out, value_len);
}

std::size_t datagram_size(std::size_t packet_len) noexcept {
  return varint::size_of(0) + varint::size_of(packet_len + 1) + 1 + packet_len;
}

void append_datagram_payload(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> packet) {
  put_varint(out, 0);
  out.insert(out.end(), packet.begin(), packet.end());
}

void append_datagram(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> packet) {
  append_header(out, static_cast<std::uint64_t>(Type::datagram), packet.size() + 1);
  append_datagram_payload(out, packet);
}

void append_address_assign(std::vector<std::uint8_t>& out, std::span<const AssignedAddress> addrs) {
  std::vector<std::uint8_t> v;
  for (const auto& a : addrs) {
    put_varint(v, a.request_id);
    v.push_back(a.addr.version);
    put_addr(v, a.addr);
    v.push_back(a.prefix_len);
  }
  append_header(out, static_cast<std::uint64_t>(Type::address_assign), v.size());
  out.insert(out.end(), v.begin(), v.end());
}

void append_route_advertisement(std::vector<std::uint8_t>& out, std::span<const IpRange> ranges) {
  std::vector<std::uint8_t> v;
  for (const auto& r : ranges) {
    v.push_back(r.start.version);
    put_addr(v, r.start);
    put_addr(v, r.end);
    v.push_back(r.protocol);
  }
  append_header(out, static_cast<std::uint64_t>(Type::route_advertisement), v.size());
  out.insert(out.end(), v.begin(), v.end());
}

void append_padding(std::vector<std::uint8_t>& out, std::uint64_t type, std::size_t value_len) {
  append_header(out, type, value_len);
  const auto off = out.size();
  out.resize(off + value_len);
  crypto::random_bytes(std::span(out).subspan(off, value_len));
}

Result<std::span<const std::uint8_t>> decode_datagram_payload(std::span<const std::uint8_t> value) {
  auto ctx = varint::decode(value);
  if (!ctx) {
    return fail(Errc::malformed);
  }
  if (ctx->value != 0) {
    return fail(Errc::unsupported);
  }
  return value.subspan(ctx->size);
}

Result<std::vector<AssignedAddress>> decode_address_assign(std::span<const std::uint8_t> value) {
  Reader r(value);
  std::vector<AssignedAddress> out;
  while (!r.empty()) {
    AssignedAddress a;
    auto id = r.varint();
    auto ver = id ? r.u8() : Result<std::uint8_t>(fail(Errc::malformed));
    if (!ver || !valid_version(*ver)) {
      return fail(Errc::malformed);
    }
    auto addr = r.addr(*ver);
    auto len = addr ? r.u8() : Result<std::uint8_t>(fail(Errc::malformed));
    if (!len || *len > (*ver == 4 ? 32 : 128)) {
      return fail(Errc::malformed);
    }
    a.request_id = *id;
    a.addr = *addr;
    a.prefix_len = *len;
    out.push_back(a);
  }
  return out;
}

Result<std::vector<IpRange>> decode_route_advertisement(std::span<const std::uint8_t> value) {
  Reader r(value);
  std::vector<IpRange> out;
  while (!r.empty()) {
    auto ver = r.u8();
    if (!ver || !valid_version(*ver)) {
      return fail(Errc::malformed);
    }
    auto start = r.addr(*ver);
    auto end = start ? r.addr(*ver) : Result<IpAddress>(fail(Errc::malformed));
    auto proto = end ? r.u8() : Result<std::uint8_t>(fail(Errc::malformed));
    if (!proto || *end < *start) {
      return fail(Errc::malformed);
    }
    if (!out.empty()) {
      const auto& prev = out.back();
      if (prev.start.version > *ver ||
          (prev.start.version == *ver &&
           (prev.protocol > *proto || (prev.protocol == *proto && !(prev.end < *start))))) {
        return fail(Errc::malformed);
      }
    }
    out.push_back(IpRange{*start, *end, *proto});
  }
  return out;
}

std::vector<IpRange> to_ip_ranges(const RangeSet& s) {
  std::vector<IpRange> out;
  out.reserve(s.ranges().size());
  for (const auto& r : s.ranges()) {
    out.push_back({IpAddress::v4(Ipv4{r.first}), IpAddress::v4(Ipv4{r.last}), 0});
  }
  return out;
}

RangeSet from_ip_ranges(std::span<const IpRange> r) {
  RangeSet s;
  for (const auto& x : r) {
    if (x.start.version == 4 && x.end.version == 4 && x.protocol == 0) {
      s.add(x.start.as_v4().value, x.end.as_v4().value);
    }
  }
  return s;
}

Result<StreamReader::Next> StreamReader::next(std::span<const std::uint8_t> b) const {
  auto t = varint::decode(b);
  if (!t) {
    return Next{View{0, {}}, 0};
  }
  auto l = varint::decode(b.subspan(t->size));
  if (!l) {
    return Next{View{0, {}}, 0};
  }
  if (l->value > max_value_) {
    return fail(Errc::too_large);
  }
  const std::size_t head = t->size + l->size;
  const auto len = static_cast<std::size_t>(l->value);
  if (b.size() - head < len) {
    return Next{View{0, {}}, 0};
  }
  return Next{View{t->value, b.subspan(head, len)}, head + len};
}

}
