#include "core/tunnel/shaping.hpp"

#include <algorithm>
#include <array>
#include <unordered_map>
#include <vector>

#include "core/base/crypto.hpp"

namespace roommate::core {

namespace {

constexpr std::uint8_t tcp_fin = 0x01;
constexpr std::uint8_t tcp_rst = 0x04;

class ShapingOff final : public TrafficShaping {
public:
  std::size_t padding_for(const packet::Meta&, Direction) override { return 0; }
};

class ShapingReality final : public TrafficShaping {
public:
  explicit ShapingReality(ShapingParams p) : p_(p), rng_(crypto::random_u64()) {
    p_.quantum = std::max<std::size_t>(p_.quantum, 1);
  }

  void observe(const packet::Meta& m, Direction) override { (void)track(m); }

  std::size_t padding_for(const packet::Meta& m, Direction) override {
    bool handshake = false;
    if (auto it = track(m); it != flows_.end() && m.payload_size > 0) {
      handshake = true;
      if (--it->second == 0) {
        flows_.erase(it);
      }
    }
    std::size_t target = round_up(m.size);
    if (handshake) {
      const std::size_t floor = p_.handshake_floor + (p_.handshake_jitter ? next() % (p_.handshake_jitter + 1) : 0);
      target = std::max(target, floor);
    }
    const std::size_t pad = target - m.size;
    c_.bytes += m.size;
    win_bytes_ += m.size;
    return spend(pad, handshake);
  }

  std::size_t batch_padding(std::size_t n) override {
    if (n <= p_.small_batch || n >= p_.handshake_floor) {
      return 0;
    }
    const std::size_t target = p_.handshake_floor + (p_.handshake_jitter ? next() % (p_.handshake_jitter + 1) : 0);
    const std::size_t pad = target - n;
    if (!allow(pad, false)) {
      return 0;
    }
    ++c_.batches;
    return pad;
  }

  // The first handshake_packets writes of a stream go up to the handshake floor (an inner TLS
  // handshake is the first thing on most streams); later small writes are rounded to the quantum.
  std::size_t stream_padding(std::size_t index, std::size_t n) override {
    c_.bytes += n;
    win_bytes_ += n;
    std::size_t target = n;
    const bool handshake = index < p_.handshake_packets && n < p_.handshake_floor;
    if (handshake) {
      target = p_.handshake_floor + (p_.handshake_jitter ? next() % (p_.handshake_jitter + 1) : 0);
    } else if (n < p_.stream_bulk) {
      target = round_up(n);
    }
    const std::size_t pad = target - n;
    return spend(pad, handshake);
  }

  ShapingCounters counters() const override { return c_; }

private:
  static std::uint32_t key(const packet::Meta& m) {
    const auto a = std::min(m.src_port, m.dst_port);
    const auto b = std::max(m.src_port, m.dst_port);
    return (std::uint32_t{a} << 16) | b;
  }

  // The padding to add, `pad` or 0, after the bytes were counted.
  std::size_t spend(std::size_t pad, bool handshake) {
    if (pad > 0) {
      if (!allow(pad, handshake)) {
        pad = 0;
      } else if (handshake) {
        ++c_.handshake_packets;
      }
    }
    if (win_bytes_ > p_.window_bytes) {
      win_bytes_ /= 2;
      win_padding_ /= 2;
    }
    return pad;
  }

  bool allow(std::size_t pad, bool handshake) {
    const std::uint64_t burst =
        handshake ? p_.burst_bytes : p_.burst_bytes - std::min(p_.handshake_reserve, p_.burst_bytes);
    const std::uint64_t allowance = burst + win_bytes_ * p_.budget_percent / 100;
    if (win_padding_ + pad > allowance) {
      ++c_.skipped;
      return false;
    }
    win_padding_ += pad;
    c_.padding += pad;
    return true;
  }

  using Flows = std::unordered_map<std::uint32_t, std::size_t>;

  Flows::iterator track(const packet::Meta& m) {
    if (m.protocol != packet::proto_tcp || p_.handshake_packets == 0) {
      return flows_.end();
    }
    const auto k = key(m);
    if ((m.tcp_flags & (tcp_fin | tcp_rst)) != 0) {
      flows_.erase(k);
      return flows_.end();
    }
    if (m.payload_starts_tls_handshake) {
      if (flows_.size() >= p_.max_flows && !flows_.contains(k)) {
        flows_.erase(flows_.begin());
      }
      return flows_.try_emplace(k, p_.handshake_packets).first;
    }
    return flows_.find(k);
  }

  std::size_t round_up(std::size_t n) const { return (n + p_.quantum - 1) / p_.quantum * p_.quantum; }

  std::uint64_t next() {
    rng_ += 0x9e3779b97f4a7c15ull;
    std::uint64_t z = rng_;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
  }

  ShapingParams p_;
  std::uint64_t rng_;
  ShapingCounters c_;
  std::uint64_t win_bytes_ = 0;
  std::uint64_t win_padding_ = 0;
  Flows flows_;
};

}

std::shared_ptr<TrafficShaping> make_shaping_off() { return std::make_shared<ShapingOff>(); }

ShapingParams shaping_params(std::span<const std::uint8_t> seed) {
  static constexpr std::array<std::uint8_t, 8> label{0x3c, 0x91, 0x0e, 0x7a, 0xb2, 0x45, 0xd8, 0x66};
  std::vector<std::uint8_t> in(seed.begin(), seed.end());
  in.insert(in.end(), label.begin(), label.end());
  const auto d = crypto::sha256(in);
  static constexpr std::array<std::size_t, 5> quanta{32, 48, 64, 96, 128};
  ShapingParams p;
  p.quantum = quanta[d[0] % quanta.size()];
  p.handshake_packets = 8 + d[1] % 9;
  p.handshake_floor = 1000 + ((std::size_t{d[2]} << 8 | d[3]) % 201);
  p.handshake_jitter = 16 + d[4] % 49;
  p.budget_percent = 15 + d[5] % 16u;
  p.small_batch = 192 + d[6] % 65u;
  return p;
}

std::shared_ptr<TrafficShaping> make_shaping_reality(ShapingParams params) {
  return std::make_shared<ShapingReality>(params);
}

}
