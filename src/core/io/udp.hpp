#pragma once

#include <functional>
#include <memory>
#include <span>

#include "core/base/errc.hpp"
#include "core/io/address.hpp"
#include "core/io/loop.hpp"

namespace roommate::core {

class UdpSocket {
public:
  using RecvFn = std::function<void(std::span<const std::uint8_t>, const core::Address&)>;
  using PrepareFn = std::function<void(int fd)>;

  static Result<std::unique_ptr<UdpSocket>> bind(Loop& loop, const core::Address& local, RecvFn on_recv);
  static Result<std::unique_ptr<UdpSocket>> connect(Loop& loop, const core::Address& remote, RecvFn on_recv,
                                                    PrepareFn prepare = nullptr);
  ~UdpSocket();
  UdpSocket(const UdpSocket&) = delete;
  UdpSocket& operator=(const UdpSocket&) = delete;

  bool send(std::span<const std::uint8_t> data, const core::Address& to);
  const core::Address& local() const noexcept { return local_; }

  struct State;

private:
  UdpSocket() = default;
  Status start();
  State* state_ = nullptr;
  core::Address local_;
  bool connected_ = false;
};

}
