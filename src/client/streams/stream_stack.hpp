#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "core/base/errc.hpp"
#include "core/io/loop.hpp"

struct tcp_pcb;
struct pbuf;
struct netif;
struct ip4_addr;

namespace roommate::client {

// CONNECT streams to the server (HTTP/2 inside REALITY, later HTTP/3). Ids are the carrier's
// stream ids.
class StreamCarrier {
public:
  virtual ~StreamCarrier() = default;
  virtual core::Result<std::int64_t> open(std::string_view authority) = 0;
  virtual bool write(std::int64_t id, std::span<const std::uint8_t> data) = 0;
  virtual void finish(std::int64_t id) = 0;
  virtual void reset(std::int64_t id) = 0;
  virtual void consumed(std::int64_t id, std::size_t n) = 0;
};

// The client end of the stream data path: the user's TCP flows end here, in lwIP, and only their
// bytes travel to the server, one CONNECT stream per flow. A new flow's SYN is held until the server
// has connected to the destination: on success lwIP answers the SYN, on failure the app gets a RST,
// so an app never sees "connected" for a site that is down.
//
// lwIP keeps global state, so only one StreamStack may exist at a time.
class StreamStack {
public:
  using Output = std::function<void(std::span<const std::uint8_t>)>;

  static core::Result<std::unique_ptr<StreamStack>> create(core::Loop& loop, Output out, unsigned mtu);
  ~StreamStack();
  StreamStack(const StreamStack&) = delete;
  StreamStack& operator=(const StreamStack&) = delete;

  // The carrier for new flows (null: new flows take the packet path). Flows keep the carrier they
  // were opened on, so a switch resets nothing.
  void set_carrier(StreamCarrier* carrier) { carrier_ = carrier; }
  // The carrier's connection is gone: its flows end (the app gets a RST). Call before destroying it.
  void remove_carrier(StreamCarrier* carrier);
  // A packet read from the TUN. Returns false when the packet takes the packet path: not TCP, a new
  // flow while no carrier accepts one, or a flow that is not ours (opened on the packet path, or
  // already ended here).
  bool input(std::span<const std::uint8_t> packet);

  // Events of a stream on the given carrier.
  void on_response(StreamCarrier* c, std::int64_t id, int status);
  void on_data(StreamCarrier* c, std::int64_t id, std::span<const std::uint8_t> data);
  void on_fin(StreamCarrier* c, std::int64_t id);
  void on_closed(StreamCarrier* c, std::int64_t id);
  void on_writable(StreamCarrier* c, std::int64_t id);

  std::size_t flows() const noexcept { return flows_.size(); }
  std::uint64_t opened() const noexcept { return opened_; }
  std::uint64_t refused() const noexcept { return refused_; }

  static constexpr std::size_t max_flows = 4096;

  struct Key {
    std::uint32_t src = 0;
    std::uint32_t dst = 0;
    std::uint16_t sport = 0;
    std::uint16_t dport = 0;
    friend auto operator<=>(const Key&, const Key&) = default;
  };
  struct Flow;

private:
  StreamStack(core::Loop& loop, Output out);
  bool start(unsigned mtu);
  void feed(std::span<const std::uint8_t> packet);
  void refuse_syn(const Flow& f);
  void drop(Flow* f);
  void erase(Flow* f);
  void ack(Flow* f);
  void pump(Flow* f);
  void check(Flow* f);
  void settle();
  void abort_all();
  void sweep();
  Flow* by_id(StreamCarrier* c, std::int64_t id);
  using Id = std::pair<StreamCarrier*, std::int64_t>;

  static std::int8_t on_accept(void* arg, tcp_pcb* pcb, std::int8_t err);
  static std::int8_t on_recv(void* arg, tcp_pcb* pcb, pbuf* p, std::int8_t err);
  static std::int8_t on_sent(void* arg, tcp_pcb* pcb, std::uint16_t len);
  static void on_err(void* arg, std::int8_t err);
  static std::int8_t netif_output(netif* nif, pbuf* p, const ip4_addr* addr);

  Output out_;
  StreamCarrier* carrier_ = nullptr;
  std::unique_ptr<netif> netif_;
  tcp_pcb* listener_ = nullptr;
  core::Timer timer_;
  std::map<Key, std::unique_ptr<Flow>> flows_;
  std::map<Id, Flow*> ids_;
  std::uint64_t opened_ = 0;
  std::uint64_t refused_ = 0;
  std::vector<std::uint8_t> obuf_;
  std::vector<std::uint8_t> ibuf_;
  // Inside lwIP (input or timers) a pcb must not be closed or aborted from its own callback: such
  // work waits in later_ until lwIP has returned.
  bool in_lwip_ = false;
  std::vector<Key> later_;
};

}
