#include "client/streams/flow_bridge.hpp"

namespace roommate::client {

std::shared_ptr<FlowBridge> FlowBridge::create(core::Loop& loop, std::shared_ptr<PacketFlow> flow, Deliver deliver) {
  return std::shared_ptr<FlowBridge>(new FlowBridge(loop, std::move(flow), std::move(deliver)));
}

FlowBridge::FlowBridge(core::Loop& loop, std::shared_ptr<PacketFlow> flow, Deliver deliver)
    : loop_(&loop), flow_(std::move(flow)), deliver_(std::move(deliver)) {}

core::Status FlowBridge::start(unsigned mtu) {
  {
    std::lock_guard lock(mutex_);
    open_ = true;
  }
  std::weak_ptr<FlowBridge> weak = weak_from_this();
  auto st = flow_->start(mtu, [weak](PacketFlow::Packets packets) {
    if (auto self = weak.lock()) {
      self->receive(packets);
    }
  });
  if (!st) {
    std::lock_guard lock(mutex_);
    open_ = false;
  }
  return st;
}

void FlowBridge::receive(PacketFlow::Packets packets) {
  std::lock_guard lock(mutex_);
  if (!open_) {
    return;
  }
  for (const auto& p : packets) {
    if (p.empty() || p.size() > max_packet || in_.bytes.size() + p.size() > inbound_limit) {
      ++dropped_;
      continue;
    }
    in_.bytes.insert(in_.bytes.end(), p.begin(), p.end());
    in_.ends.push_back(in_.bytes.size());
  }
  if (!in_.ends.empty() && !drain_posted_) {
    drain_posted_ = true;
    loop_->post([self = shared_from_this()] { self->drain(); });
  }
}

void FlowBridge::drain() {
  {
    std::lock_guard lock(mutex_);
    drain_posted_ = false;
    if (!open_) {
      return;
    }
    taken_.clear();
    std::swap(taken_, in_);
  }
  const Deliver deliver = deliver_;
  std::size_t start = 0;
  for (const std::size_t end : taken_.ends) {
    if (!deliver_) {
      return;
    }
    deliver(std::span<const std::uint8_t>(taken_.bytes.data() + start, end - start));
    start = end;
  }
}

void FlowBridge::send(std::span<const std::uint8_t> packet) {
  if (!deliver_ || packet.empty() || packet.size() > max_packet) {
    return;
  }
  if (out_.bytes.size() + packet.size() > outbound_limit) {
    flush();
  }
  out_.bytes.insert(out_.bytes.end(), packet.begin(), packet.end());
  out_.ends.push_back(out_.bytes.size());
  if (!flush_posted_) {
    flush_posted_ = true;
    loop_->post([self = shared_from_this()] {
      self->flush_posted_ = false;
      self->flush();
    });
  }
}

void FlowBridge::flush() {
  if (out_.ends.empty()) {
    return;
  }
  if (!deliver_) {
    out_.clear();
    return;
  }
  std::vector<std::span<const std::uint8_t>> batch;
  batch.reserve(out_.ends.size());
  std::size_t start = 0;
  for (const std::size_t end : out_.ends) {
    batch.emplace_back(out_.bytes.data() + start, end - start);
    start = end;
  }
  flow_->write(batch);
  out_.clear();
}

void FlowBridge::close() {
  if (!deliver_) {
    return;
  }
  flush();
  {
    std::lock_guard lock(mutex_);
    open_ = false;
    in_.clear();
  }
  deliver_ = nullptr;
  flow_->stop();
}

std::uint64_t FlowBridge::dropped() const {
  std::lock_guard lock(mutex_);
  return dropped_;
}

}
