#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

#include "client/streams/stream_stack.hpp"
#include "core/io/loop.hpp"

// Packets from the TUN into the client's stream stack (lwIP), mixed with two carriers' answers
// (responses, data, FINs, closes, pause and resume), switches of the carrier for new flows and
// carriers going away. Checksums of IPv4/TCP packets are fixed up so the input gets past lwIP's
// checks and reaches TCP. One stack lives across inputs (lwIP is global); each input starts with every
// flow aborted.

namespace {

using roommate::client::StreamStack;
using roommate::core::StreamCarrier;

struct Carrier final : StreamCarrier {
  std::vector<std::int64_t> opened;
  std::int64_t next = 1;
  bool accept_writes = true;
  roommate::core::Result<std::int64_t> open(std::string_view) override {
    if (opened.size() >= 64) {
      return roommate::core::fail(roommate::core::Errc::rejected);
    }
    opened.push_back(next);
    return next++;
  }
  bool write(std::int64_t, std::span<const std::uint8_t>) override { return accept_writes; }
  void set_handlers(roommate::core::StreamHandlers) override {}
  void accept(std::int64_t) override {}
  void refuse(std::int64_t, int) override {}
  void finish(std::int64_t) override {}
  void reset(std::int64_t) override {}
  void consumed(std::int64_t, std::size_t) override {}
};

std::uint16_t fold(std::uint32_t sum) {
  while (sum >> 16) {
    sum = (sum & 0xffff) + (sum >> 16);
  }
  return static_cast<std::uint16_t>(~sum);
}

std::uint32_t add(const std::uint8_t* p, std::size_t n, std::uint32_t sum = 0) {
  for (std::size_t i = 0; i + 1 < n; i += 2) {
    sum += static_cast<std::uint32_t>((p[i] << 8) | p[i + 1]);
  }
  if (n % 2 != 0) {
    sum += static_cast<std::uint32_t>(p[n - 1] << 8);
  }
  return sum;
}

void fix_checksums(std::vector<std::uint8_t>& pkt) {
  if (pkt.size() < 40 || (pkt[0] >> 4) != 4) {
    return;
  }
  pkt[0] = 0x45;
  pkt[9] = 6;
  const auto total = static_cast<std::uint16_t>(pkt.size());
  pkt[2] = static_cast<std::uint8_t>(total >> 8);
  pkt[3] = static_cast<std::uint8_t>(total);
  pkt[6] &= 0x40;  // no fragments
  pkt[7] = 0;
  pkt[10] = pkt[11] = 0;
  const auto ih = fold(add(pkt.data(), 20));
  pkt[10] = static_cast<std::uint8_t>(ih >> 8);
  pkt[11] = static_cast<std::uint8_t>(ih);
  std::uint8_t* t = pkt.data() + 20;
  const std::size_t tlen = pkt.size() - 20;
  t[12] = static_cast<std::uint8_t>((std::min<std::size_t>(t[12] >> 4, tlen / 4) << 4) & 0xf0);
  if ((t[12] >> 4) < 5) {
    t[12] = 0x50;
  }
  t[16] = t[17] = 0;
  std::uint32_t sum = add(pkt.data() + 12, 8);
  sum += 6 + static_cast<std::uint32_t>(tlen);
  const auto th = fold(add(t, tlen, sum));
  t[16] = static_cast<std::uint8_t>(th >> 8);
  t[17] = static_cast<std::uint8_t>(th);
}

struct Rig {
  std::unique_ptr<roommate::core::Loop> loop = *roommate::core::Loop::create();
  std::unique_ptr<StreamStack> stack;
  Carrier carriers[2];
  Rig() {
    stack = std::move(*StreamStack::create(*loop, [](std::span<const std::uint8_t>) {}, 1280));
  }
};

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  static Rig rig;
  for (auto& c : rig.carriers) {
    rig.stack->remove_carrier(&c);
    c.opened.clear();
  }
  rig.stack->set_carrier(&rig.carriers[0]);
  std::size_t i = 0;
  auto byte = [&]() -> std::uint8_t { return i < size ? data[i++] : 0; };
  Carrier* cur = &rig.carriers[0];
  auto pick = [&]() -> std::int64_t {
    cur = &rig.carriers[byte() & 1];
    if (cur->opened.empty()) {
      return 0;
    }
    return cur->opened[byte() % cur->opened.size()];
  };
  while (i < size) {
    switch (byte() % 10) {
      case 0: {
        const std::size_t want = 40 + byte() % 200;
        const std::size_t n = std::min(size - i, want);
        std::vector<std::uint8_t> pkt(data + i, data + i + n);
        i += n;
        fix_checksums(pkt);
        (void)rig.stack->input(pkt);
        break;
      }
      case 1: {
        const auto id = pick();
        rig.stack->on_response(cur, id, (byte() & 1) != 0 ? 200 : 403);
        break;
      }
      case 2: {
        const auto id = pick();
        const std::size_t want = byte();
        const std::size_t n = std::min(size - i, want);
        rig.stack->on_data(cur, id, std::span(data + i, n));
        i += n;
        break;
      }
      case 3: {
        const auto id = pick();
        rig.stack->on_fin(cur, id);
        break;
      }
      case 4: {
        const auto id = pick();
        rig.stack->on_closed(cur, id);
        break;
      }
      case 5: {
        const auto id = pick();
        rig.stack->on_writable(cur, id);
        break;
      }
      case 6: {
        auto& c = rig.carriers[byte() & 1];
        c.accept_writes = !c.accept_writes;
        break;
      }
      case 7: {
        const auto v = byte() % 3;
        rig.stack->set_carrier(v == 2 ? nullptr : &rig.carriers[v]);
        break;
      }
      case 8: {
        const auto id = pick();
        rig.stack->on_data(cur, id, std::vector<std::uint8_t>(64 * 1024, 0x5a));
        break;
      }
      case 9: {
        auto& c = rig.carriers[byte() & 1];
        rig.stack->remove_carrier(&c);
        c.opened.clear();
        break;
      }
    }
  }
  return 0;
}
