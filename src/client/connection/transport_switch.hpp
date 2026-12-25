#pragma once

#include <functional>
#include <memory>
#include <span>

#include "client/connection/quic_path.hpp"
#include "client/connection/ws_client.hpp"
#include "client/settings.hpp"
#include "client/streams/stream_routing.hpp"
#include "core/io/loop.hpp"
#include "core/transport/transport.hpp"
#include "core/tunnel/tunnel.hpp"
#include "core/wire/proto.hpp"

namespace roommate::client {

// Which connection carries the traffic: the one the client signed in over, or QUIC. The decisions are those
// of core::transport; this class carries them out.
class TransportSwitch {
public:
  struct Hooks {
    std::function<void(const core::proto::Message&)> send;
    std::function<void()> switched;
    std::function<void(core::Errc)> quic_failed;
  };

  // `settings`, `tunnel` and `streams` must outlive this object.
  TransportSwitch(core::Loop& loop, const ClientSettings& settings, core::Tunnel& tunnel, StreamRouting& streams,
                  std::function<void(int)> protect, Hooks hooks);

  // Signed in over `ws`. A session that was resumed keeps the QUIC connection it has.
  void attach(WsClient& ws, bool resumed, bool streams_offered, unsigned mtu);
  // The connection it signed in over is gone.
  void detach();
  // The device is on another network: QUIC starts again from the beginning.
  void restart();
  void on_offer(const core::proto::UdpOffer& offer, const QuicLogin& login);
  void on_event(core::transport::TransportEvent e);
  // `graceful` tells the server.
  void stop(bool graceful);

  core::transport::Use use() const noexcept { return use_; }
  bool quic_active() const noexcept { return machine_.state() == core::transport::TransportState::quic_active; }

private:
  core::transport::TransportMachine new_machine() const;
  void apply(const core::transport::Actions& a);
  void on_quic_closed();

  core::Loop& loop_;
  const ClientSettings& settings_;
  core::Tunnel& tunnel_;
  StreamRouting& streams_;
  Hooks hooks_;
  core::transport::TransportMachine machine_;
  core::Timer wake_;
  std::unique_ptr<core::WsPipe> ws_pipe_;
  QuicPath quic_;
  core::transport::Use use_ = core::transport::Use::ws;
  unsigned mtu_ = 1280;
};

}
