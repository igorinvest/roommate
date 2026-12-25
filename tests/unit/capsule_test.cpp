#include <vector>

#include <gtest/gtest.h>

#include "core/wire/capsule.hpp"

namespace cap = roommate::core::capsule;
using roommate::core::Errc;
using roommate::core::Ipv4;

namespace {
cap::IpAddress v4(const char* s) { return cap::IpAddress::v4(*Ipv4::parse(s)); }
}

TEST(Capsule, DatagramRoundTrip) {
  const std::vector<std::uint8_t> pkt = {0x45, 0x00, 0x00, 0x14, 1, 2, 3};
  std::vector<std::uint8_t> msg;
  cap::append_datagram(msg, pkt);
  EXPECT_EQ(msg.size(), cap::datagram_size(pkt.size()));
  int n = 0;
  ASSERT_TRUE(cap::for_each(msg, [&](cap::View v) -> roommate::core::Status {
    ++n;
    EXPECT_EQ(v.type, 0u);
    auto p = cap::decode_datagram_payload(v.value);
    EXPECT_TRUE(p);
    EXPECT_TRUE(std::equal(p->begin(), p->end(), pkt.begin(), pkt.end()));
    return {};
  }));
  EXPECT_EQ(n, 1);
}

TEST(Capsule, SeveralCapsulesInOneMessage) {
  std::vector<std::uint8_t> msg;
  const std::vector<std::uint8_t> a(100, 0xaa), b(2000, 0xbb);
  cap::append_datagram(msg, a);
  cap::append_padding(msg, cap::default_padding_type, 37);
  cap::append_datagram(msg, b);
  std::vector<std::uint64_t> types;
  std::vector<std::size_t> sizes;
  ASSERT_TRUE(cap::for_each(msg, [&](cap::View v) -> roommate::core::Status {
    types.push_back(v.type);
    sizes.push_back(v.value.size());
    return {};
  }));
  EXPECT_EQ(types, (std::vector<std::uint64_t>{0, cap::default_padding_type, 0}));
  EXPECT_EQ(sizes, (std::vector<std::size_t>{101, 37, 2001}));
}

TEST(Capsule, TruncatedMessageRejectedWhole) {
  std::vector<std::uint8_t> msg;
  cap::append_datagram(msg, std::vector<std::uint8_t>(50, 1));
  msg.pop_back();
  EXPECT_EQ(cap::validate(msg).error(), Errc::malformed);
  EXPECT_EQ(cap::validate(std::vector<std::uint8_t>{0x00, 0x40}).error(), Errc::malformed);
  EXPECT_TRUE(cap::validate({}));
}

TEST(Capsule, NonZeroContextUnsupported) {
  const std::vector<std::uint8_t> v = {0x01, 0x45};
  EXPECT_EQ(cap::decode_datagram_payload(v).error(), Errc::unsupported);
}

TEST(Capsule, AddressAssignRoundTrip) {
  std::vector<cap::AssignedAddress> in = {{0, v4("10.66.0.2"), 32}};
  cap::AssignedAddress six;
  six.request_id = 7;
  six.addr.version = 6;
  six.addr.bytes = {0xfd, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
  six.prefix_len = 128;
  in.push_back(six);
  std::vector<std::uint8_t> msg;
  cap::append_address_assign(msg, in);
  ASSERT_TRUE(cap::for_each(msg, [&](cap::View v) -> roommate::core::Status {
    EXPECT_EQ(v.type, 1u);
    auto out = cap::decode_address_assign(v.value);
    EXPECT_TRUE(out);
    EXPECT_EQ(*out, in);
    return {};
  }));
}

TEST(Capsule, AddressAssignRejectsBadFields) {
  EXPECT_FALSE(cap::decode_address_assign(std::vector<std::uint8_t>{0x00, 0x05, 1, 2, 3, 4, 32}));
  EXPECT_FALSE(cap::decode_address_assign(std::vector<std::uint8_t>{0x00, 0x04, 1, 2, 3, 4, 33}));
  EXPECT_FALSE(cap::decode_address_assign(std::vector<std::uint8_t>{0x00, 0x04, 1, 2, 3}));
}

TEST(Capsule, RouteAdvertisementRoundTripAndOrdering) {
  std::vector<cap::IpRange> in = {{v4("0.0.0.0"), v4("9.255.255.255"), 0}, {v4("11.0.0.0"), v4("255.255.255.255"), 0}};
  std::vector<std::uint8_t> msg;
  cap::append_route_advertisement(msg, in);
  ASSERT_TRUE(cap::for_each(msg, [&](cap::View v) -> roommate::core::Status {
    auto out = cap::decode_route_advertisement(v.value);
    EXPECT_TRUE(out);
    EXPECT_EQ(*out, in);
    return {};
  }));

  std::vector<cap::IpRange> overlap = {{v4("10.0.0.0"), v4("10.0.0.255"), 0}, {v4("10.0.0.128"), v4("10.0.1.0"), 0}};
  std::vector<cap::IpRange> reversed = {{v4("10.0.0.9"), v4("10.0.0.1"), 0}};
  for (const auto& bad : {overlap, reversed}) {
    std::vector<std::uint8_t> m;
    cap::append_route_advertisement(m, bad);
    ASSERT_TRUE(cap::for_each(m, [&](cap::View v) -> roommate::core::Status {
      EXPECT_FALSE(cap::decode_route_advertisement(v.value));
      return {};
    }));
  }
}

TEST(CapsuleStream, ReassemblesAcrossFeedsAndLimitsSize) {
  using namespace roommate::core;
  std::vector<std::uint8_t> wire;
  capsule::append_header(wire, capsule::default_control_type, 3);
  wire.insert(wire.end(), {'a', 'b', 'c'});
  const std::uint8_t pkt[] = {0x45, 0, 0, 20};
  capsule::append_datagram(wire, pkt);
  capsule::StreamReader r(1024);
  std::vector<std::uint64_t> types;
  std::size_t raw_total = 0;
  for (std::size_t i = 0; i < wire.size(); ++i) {
    auto st = r.feed(std::span(wire).subspan(i, 1), [&](capsule::View v, std::span<const std::uint8_t> raw) {
      types.push_back(v.type);
      raw_total += raw.size();
      return Status{};
    });
    ASSERT_TRUE(st);
  }
  ASSERT_EQ(types.size(), 2u);
  EXPECT_EQ(types[0], capsule::default_control_type);
  EXPECT_EQ(types[1], 0u);
  EXPECT_EQ(raw_total, wire.size());
  EXPECT_EQ(r.buffered(), 0u);

  capsule::StreamReader small(2);
  std::vector<std::uint8_t> big;
  capsule::append_header(big, 0, 3);
  big.insert(big.end(), {1, 2, 3});
  EXPECT_FALSE(small.feed(big, [](capsule::View, std::span<const std::uint8_t>) { return Status{}; }));
}
