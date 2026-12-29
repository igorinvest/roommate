#include "client/device.hpp"

#ifndef _WIN32
#include <unistd.h>
#endif

namespace roommate::client {

namespace {

// Packets read in one go, so that a busy interface does not hold up the connection.
constexpr int read_batch = 64;

}

#ifdef _WIN32
// Windows has no descriptors to read packets from: its interface is a PacketFlow.
long PacketIO::read(int, std::span<std::uint8_t>) { return -1; }

bool PacketIO::write(int, std::span<const std::uint8_t>) { return false; }
#else
long PacketIO::read(int fd, std::span<std::uint8_t> out) { return ::read(fd, out.data(), out.size()); }

bool PacketIO::write(int fd, std::span<const std::uint8_t> packet) {
  return ::write(fd, packet.data(), packet.size()) == static_cast<long>(packet.size());
}
#endif

core::Status Device::open(unsigned mtu) {
  if (platform_.packets) {
    auto fd = platform_.packets->open(mtu);
    if (!fd) {
      return core::fail(fd.error());
    }
    fd_ = *fd;
  } else {
    flow_ = FlowBridge::create(loop_, platform_.flow, on_packet_);
    if (auto st = flow_->start(mtu); !st) {
      flow_.reset();
      return st;
    }
  }
  opened_ = true;
  return {};
}

core::Status Device::configure(const TunnelConfig& config) {
  if (auto st = platform_.network->apply(name(), config); !st) {
    return st;
  }
  address_ = config.address;
  address6_ = config.address6;
  if (fd_ < 0) {
    return {};
  }
  auto poll = core::Poll::readable(loop_, fd_, [this](int status) {
    if (status >= 0) {
      read();
    }
  });
  if (!poll) {
    return core::fail(poll.error());
  }
  poll_ = std::move(*poll);
  return {};
}

core::Status Device::update_routes(const std::vector<core::capsule::IpRange>& routes) {
  return platform_.network->update_routes(name(), routes);
}

std::string Device::name() const { return platform_.flow ? platform_.flow->name() : platform_.packets->name(); }

void Device::read() {
  for (int i = 0; i < read_batch && fd_ >= 0; ++i) {
    const auto n = platform_.packets->read(fd_, buffer_);
    if (n <= 0) {
      return;
    }
    on_packet_(std::span(buffer_).first(static_cast<std::size_t>(n)));
  }
}

void Device::write(std::span<const std::uint8_t> pkt) {
  if (fd_ >= 0) {
    (void)platform_.packets->write(fd_, pkt);
  } else if (flow_) {
    flow_->send(pkt);
  }
}

void Device::close() {
  poll_.reset();
  if (flow_) {
    flow_->close();
    flow_.reset();
  }
  if (address_) {
    platform_.network->revert();
    address_.reset();
    address6_.reset();
  }
  if (fd_ >= 0) {
    platform_.packets->close();
    fd_ = -1;
  }
  opened_ = false;
}

}
