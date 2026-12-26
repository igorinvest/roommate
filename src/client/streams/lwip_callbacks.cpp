#include "client/streams/lwip_callbacks.hpp"

namespace roommate::client {

void StreamStack::Lwip::listen(tcp_pcb* listener, StreamStack* stack) {
  tcp_arg(listener, stack);
  tcp_accept(listener, stack == nullptr ? nullptr : &accepted);
}

void StreamStack::Lwip::attach(tcp_pcb* pcb, Flow* flow) {
  tcp_arg(pcb, flow);
  tcp_recv(pcb, &received);
  tcp_sent(pcb, &sent);
  tcp_err(pcb, &failed);
}

void StreamStack::Lwip::detach(tcp_pcb* pcb) {
  tcp_arg(pcb, nullptr);
  tcp_recv(pcb, nullptr);
  tcp_sent(pcb, nullptr);
  tcp_err(pcb, nullptr);
}

// The argument of a connection's functions is its flow; the stack is the one its interface belongs to.
StreamStack* StreamStack::Lwip::current() {
  return netif_default != nullptr ? static_cast<StreamStack*>(netif_default->state) : nullptr;
}

err_t StreamStack::Lwip::accepted(void* stack, tcp_pcb* pcb, err_t err) {
  if (stack == nullptr || pcb == nullptr || err != ERR_OK) {
    return ERR_VAL;
  }
  return static_cast<StreamStack*>(stack)->on_accept(pcb) ? ERR_OK : ERR_ABRT;
}

err_t StreamStack::Lwip::received(void* flow, tcp_pcb* pcb, pbuf* p, err_t) {
  StreamStack* stack = current();
  if (flow == nullptr || stack == nullptr) {
    if (p != nullptr) {
      tcp_recved(pcb, p->tot_len);
      pbuf_free(p);
    }
  } else if (p == nullptr) {
    stack->on_app_fin(static_cast<Flow*>(flow));
  } else {
    stack->on_app_data(static_cast<Flow*>(flow), p);
    pbuf_free(p);
  }
  return ERR_OK;
}

err_t StreamStack::Lwip::sent(void* flow, tcp_pcb*, u16_t len) {
  if (StreamStack* stack = current(); flow != nullptr && stack != nullptr) {
    stack->on_app_took(static_cast<Flow*>(flow), len);
  }
  return ERR_OK;
}

void StreamStack::Lwip::failed(void* flow, err_t) {
  if (StreamStack* stack = current(); flow != nullptr && stack != nullptr) {
    stack->on_app_gone(static_cast<Flow*>(flow));
  }
}

err_t StreamStack::Lwip::output(netif* nif, pbuf* p, const ip4_addr_t*) {
  if (nif->state != nullptr && p != nullptr) {
    static_cast<StreamStack*>(nif->state)->to_app(p);
  }
  return ERR_OK;
}

err_t StreamStack::Lwip::output6(netif* nif, pbuf* p, const ip6_addr_t*) { return output(nif, p, nullptr); }

}
