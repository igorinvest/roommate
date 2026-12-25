#pragma once

// Test adapter: drives the client through PacketFlow (the callback interface that iOS uses)
// on top of an ordinary tunnel device. A thread of its own reads the device and hands
// packets over in batches, the way NEPacketTunnelFlow calls back from its own queue.
// Enabled with ROOMMATE_TEST_PACKET_FLOW=1, so the end-to-end suites can run in this mode.

#include <array>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include <poll.h>
#include <unistd.h>

#include "client/platform.hpp"

namespace roommate::app {

class ThreadPacketFlow final : public client::PacketFlow {
public:
  explicit ThreadPacketFlow(std::shared_ptr<client::PacketIO> io) : io_(std::move(io)) {}
  ~ThreadPacketFlow() override { stop(); }

  core::Status start(unsigned mtu, Inbound inbound) override {
    auto fd = io_->open(mtu);
    if (!fd) {
      return core::fail(fd.error());
    }
    if (::pipe(wake_.data()) != 0) {
      io_->close();
      return core::fail(core::Errc::io);
    }
    fd_ = *fd;
    running_ = true;
    reader_ = std::thread([this, inbound = std::move(inbound)] { read_loop(inbound); });
    return {};
  }

  void write(Packets packets) override {
    for (const auto& p : packets) {
      (void)io_->write(fd_, p);
    }
  }

  void stop() override {
    if (!running_.exchange(false)) {
      return;
    }
    const char b = 0;
    (void)::write(wake_[1], &b, 1);
    reader_.join();
    ::close(wake_[0]);
    ::close(wake_[1]);
    io_->close();
    fd_ = -1;
  }

  std::string name() const override { return io_->name(); }

private:
  static constexpr std::size_t batch = 64;

  void read_loop(const Inbound& inbound) {
    std::vector<std::array<std::uint8_t, 65536>> bufs(batch);
    std::vector<std::span<const std::uint8_t>> packets;
    while (running_) {
      pollfd fds[2] = {{fd_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
      if (::poll(fds, 2, -1) < 0 || (fds[1].revents & POLLIN) != 0) {
        continue;
      }
      if ((fds[0].revents & (POLLERR | POLLNVAL)) != 0) {
        return;
      }
      packets.clear();
      for (std::size_t i = 0; i < batch; ++i) {
        const long n = io_->read(fd_, bufs[i]);
        if (n <= 0) {
          break;
        }
        packets.emplace_back(bufs[i].data(), static_cast<std::size_t>(n));
      }
      if (!packets.empty()) {
        inbound(packets);
      }
    }
  }

  std::shared_ptr<client::PacketIO> io_;
  int fd_ = -1;
  std::array<int, 2> wake_{-1, -1};
  std::atomic<bool> running_{false};
  std::thread reader_;
};

}
