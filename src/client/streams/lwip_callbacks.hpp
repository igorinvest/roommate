#pragma once

#include "client/streams/stream_stack.hpp"

// After the system's own headers: lwIP defines some of their names as macros.
extern "C" {
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
}

namespace roommate::client {

// How lwIP calls the stack. It is C and takes only plain functions, so each function here passes its call on to the
// StreamStack; what happens then is decided there.
struct StreamStack::Lwip {
  static void listen(tcp_pcb* listener, StreamStack* stack);
  static void attach(tcp_pcb* pcb, Flow* flow);
  // lwIP reports nothing more about this connection.
  static void detach(tcp_pcb* pcb);
  static err_t output(netif* nif, pbuf* p, const ip4_addr_t* addr);
  static err_t output6(netif* nif, pbuf* p, const ip6_addr_t* addr);

private:
  static err_t accepted(void* stack, tcp_pcb* pcb, err_t err);
  static err_t received(void* flow, tcp_pcb* pcb, pbuf* p, err_t err);
  static err_t sent(void* flow, tcp_pcb* pcb, u16_t len);
  static void failed(void* flow, err_t err);
  static StreamStack* current();
};

}
