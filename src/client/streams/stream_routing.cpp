#include "client/streams/stream_routing.hpp"

namespace roommate::client {

using core::StreamCarrier;
using core::StreamId;

StreamRouting::StreamRouting(core::Loop& loop, Output to_tun, Failed failed, StreamStack* shared)
    : loop_(loop), to_tun_(std::move(to_tun)), failed_(std::move(failed)), shared_(shared != nullptr), stack_(shared) {}

StreamRouting::~StreamRouting() { reset(); }

void StreamRouting::start_ws(StreamCarrier* ws, unsigned mtu) {
  stop_ws();
  if (ws != nullptr && ensure_stack(mtu)) {
    ws_ = ws;
    listen(ws);
  }
  select_carrier();
}

void StreamRouting::stop_ws() { remove(ws_); }

void StreamRouting::use_quic(StreamCarrier* quic, unsigned mtu) {
  if (quic != quic_) {
    drop_quic();
    if (quic != nullptr && ensure_stack(mtu)) {
      quic_ = quic;
      listen(quic);
    }
  }
  select_carrier();
}

void StreamRouting::drop_quic() { remove(quic_); }

void StreamRouting::prefer_quic(bool quic) { prefer_quic_ = quic; }

bool StreamRouting::input(std::span<const std::uint8_t> packet) {
  return !shared_ && (ws_ != nullptr || quic_ != nullptr) && stack_ != nullptr && stack_->input(packet);
}

void StreamRouting::reset() {
  stop_ws();
  drop_quic();
  if (!shared_) {
    stack_ = nullptr;
    own_.reset();
  }
}

bool StreamRouting::ensure_stack(unsigned mtu) {
  if (stack_ == nullptr) {
    auto st = StreamStack::create(loop_, to_tun_, mtu);
    if (!st) {
      failed_(st.error());
      return false;
    }
    own_ = std::move(*st);
    stack_ = own_.get();
  }
  return true;
}

void StreamRouting::listen(StreamCarrier* c) {
  // The stack may go before the connection does.
  auto to_stack = [this, c](auto event) {
    return [this, c, event](StreamId id, auto... what) {
      if (stack_ != nullptr) {
        (*stack_.*event)(c, id, what...);
      }
    };
  };
  c->set_handlers({.on_response = to_stack(&StreamStack::on_response),
                   .on_data = to_stack(&StreamStack::on_data),
                   .on_fin = to_stack(&StreamStack::on_fin),
                   .on_closed = to_stack(&StreamStack::on_closed),
                   .on_writable = to_stack(&StreamStack::on_writable)});
}

void StreamRouting::remove(StreamCarrier*& carrier) {
  if (carrier == nullptr) {
    return;
  }
  if (stack_ != nullptr) {
    stack_->remove_carrier(carrier);
  }
  carrier = nullptr;
  select_carrier();
}

// New TCP flows go to the connection that carries the tunnel. Flows keep the connection they started on, so a
// transport switch resets nothing.
void StreamRouting::select_carrier() {
  if (stack_ != nullptr && !shared_) {
    stack_->set_carrier(carrier());
  }
}

}
