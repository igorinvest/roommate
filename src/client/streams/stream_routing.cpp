#include "client/streams/stream_routing.hpp"

namespace roommate::client {

// The REALITY connection's HTTP/2 session as the stream stack's carrier.
class WsCarrier final : public StreamCarrier {
public:
  explicit WsCarrier(WsClient& ws) : ws_(ws) {}
  core::Result<std::int64_t> open(std::string_view authority) override {
    auto id = ws_.open_stream(authority);
    if (!id) {
      return core::fail(id.error());
    }
    return std::int64_t{*id};
  }
  bool write(std::int64_t id, std::span<const std::uint8_t> data) override {
    return ws_.stream_write(static_cast<std::int32_t>(id), data);
  }
  void finish(std::int64_t id) override { ws_.stream_finish(static_cast<std::int32_t>(id)); }
  void reset(std::int64_t id) override { ws_.stream_reset(static_cast<std::int32_t>(id)); }
  void consumed(std::int64_t id, std::size_t n) override { ws_.stream_consumed(static_cast<std::int32_t>(id), n); }

private:
  WsClient& ws_;
};

// A QUIC connection's HTTP/3 session as the stream stack's carrier.
class QuicCarrier final : public StreamCarrier {
public:
  explicit QuicCarrier(core::quic::Conn& c) : c_(c) {}
  core::Result<std::int64_t> open(std::string_view authority) override { return c_.open_stream(authority); }
  bool write(std::int64_t id, std::span<const std::uint8_t> data) override { return c_.stream_write(id, data); }
  void finish(std::int64_t id) override { c_.stream_finish(id); }
  void reset(std::int64_t id) override { c_.stream_reset(id); }
  void consumed(std::int64_t id, std::size_t n) override { c_.stream_consumed(id, n); }
  const core::quic::Conn& conn() const noexcept { return c_; }

private:
  core::quic::Conn& c_;
};

StreamRouting::StreamRouting(core::Loop& loop, Output to_tun, Failed failed)
    : loop_(loop), to_tun_(std::move(to_tun)), failed_(std::move(failed)) {}

StreamRouting::~StreamRouting() { reset(); }

// When the server offers streams, TCP leaves the packet path. The REALITY or WS connection
// carries them through its HTTP/2 session; QUIC through HTTP/3 (use_quic).
void StreamRouting::start_ws(WsClient* ws, bool wanted, unsigned mtu) {
  stop_ws();
  if (!wanted || ws == nullptr || !ensure_stack(mtu)) {
    select_carrier();
    return;
  }
  ws_carrier_ = std::make_unique<WsCarrier>(*ws);
  StreamCarrier* c = ws_carrier_.get();
  ws->set_stream_callbacks(WsClient::StreamCallbacks{
      [this, c](std::int32_t id, int status) {
        if (stack_) {
          stack_->on_response(c, id, status);
        }
      },
      [this, c](std::int32_t id, std::span<const std::uint8_t> d) {
        if (stack_) {
          stack_->on_data(c, id, d);
        }
      },
      [this, c](std::int32_t id) {
        if (stack_) {
          stack_->on_fin(c, id);
        }
      },
      [this, c](std::int32_t id) {
        if (stack_) {
          stack_->on_closed(c, id);
        }
      },
      [this, c](std::int32_t id) {
        if (stack_) {
          stack_->on_writable(c, id);
        }
      }});
  select_carrier();
}

// The REALITY or WS connection is gone: its flows end.
void StreamRouting::stop_ws() {
  if (!ws_carrier_) {
    return;
  }
  if (stack_) {
    stack_->remove_carrier(ws_carrier_.get());
  }
  ws_carrier_.reset();
  select_carrier();
}

// QUIC carries TCP streams over HTTP/3 once its connect-ip stream is up and the server offers
// streams.
void StreamRouting::use_quic(core::quic::Conn* conn, bool wanted, unsigned mtu) {
  if (conn == nullptr || !wanted) {
    drop_quic();
    return;
  }
  if (!ensure_stack(mtu)) {
    return;
  }
  if (quic_carrier_ && &quic_carrier_->conn() != conn) {
    drop_quic();
  }
  if (!quic_carrier_) {
    quic_carrier_ = std::make_unique<QuicCarrier>(*conn);
  }
  select_carrier();
}

void StreamRouting::drop_quic() {
  if (!quic_carrier_) {
    return;
  }
  if (stack_) {
    stack_->remove_carrier(quic_carrier_.get());
  }
  quic_carrier_.reset();
  select_carrier();
}

void StreamRouting::prefer_quic(bool quic) { prefer_quic_ = quic; }

// New TCP flows go to the connection that carries the tunnel: QUIC while it does, else REALITY or
// WS. Flows keep the connection they started on, so a transport switch resets nothing.
void StreamRouting::select_carrier() {
  if (!stack_) {
    active_ = false;
    return;
  }
  StreamCarrier* c = prefer_quic_ && quic_carrier_ ? quic_carrier() : static_cast<StreamCarrier*>(ws_carrier_.get());
  stack_->set_carrier(c);
  active_ = ws_carrier_ != nullptr || quic_carrier_ != nullptr;
}

bool StreamRouting::input(std::span<const std::uint8_t> packet) { return active_ && stack_ && stack_->input(packet); }

void StreamRouting::reset() {
  stop_ws();
  drop_quic();
  stack_.reset();
  active_ = false;
}

bool StreamRouting::ensure_stack(unsigned mtu) {
  if (!stack_) {
    auto st = StreamStack::create(loop_, to_tun_, mtu);
    if (!st) {
      active_ = false;
      failed_(st.error());
      return false;
    }
    stack_ = std::move(*st);
  }
  return true;
}

StreamCarrier* StreamRouting::quic_carrier() const { return quic_carrier_.get(); }

void StreamRouting::quic_response(std::int64_t id, int status) {
  if (stack_) {
    stack_->on_response(quic_carrier(), id, status);
  }
}

void StreamRouting::quic_data(std::int64_t id, std::span<const std::uint8_t> data) {
  if (stack_) {
    stack_->on_data(quic_carrier(), id, data);
  }
}

void StreamRouting::quic_fin(std::int64_t id) {
  if (stack_) {
    stack_->on_fin(quic_carrier(), id);
  }
}

void StreamRouting::quic_closed(std::int64_t id) {
  if (stack_) {
    stack_->on_closed(quic_carrier(), id);
  }
}

void StreamRouting::quic_writable(std::int64_t id) {
  if (stack_) {
    stack_->on_writable(quic_carrier(), id);
  }
}

}
