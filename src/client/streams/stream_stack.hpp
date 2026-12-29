#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "core/base/errc.hpp"
#include "core/base/net.hpp"
#include "core/io/loop.hpp"
#include "core/io/streams.hpp"

struct tcp_pcb;
struct pbuf;
struct netif;

namespace roommate::client {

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
  void set_carrier(core::StreamCarrier* carrier) { carrier_ = carrier; }
  // Where one new flow goes: over which connection, and to which address on its server.
  struct Way {
    core::StreamCarrier* carrier = nullptr;
    core::Destination to;
  };
  struct Key;
  // Asked for every new flow instead of the one carrier; nothing: the flow takes the packet path.
  using Choose = std::function<std::optional<Way>(const Key&)>;
  void set_choice(Choose choose) { choose_ = std::move(choose); }
  // The carrier's connection is gone: its flows end (the app gets a RST). Call before destroying it.
  void remove_carrier(core::StreamCarrier* carrier);
  // A packet read from the TUN, IPv4 or IPv6. Returns false when the packet takes the packet path: not TCP, a new
  // flow while no carrier accepts one, or a flow that is not ours (opened on the packet path, or
  // already ended here).
  bool input(std::span<const std::uint8_t> packet);

  // Events of a stream on the given carrier.
  void on_response(core::StreamCarrier* c, core::StreamId id, int status);
  void on_data(core::StreamCarrier* c, core::StreamId id, std::span<const std::uint8_t> data);
  void on_fin(core::StreamCarrier* c, core::StreamId id);
  void on_closed(core::StreamCarrier* c, core::StreamId id);
  void on_writable(core::StreamCarrier* c, core::StreamId id);

  std::size_t flows() const noexcept { return flows_.size(); }
  std::uint64_t opened() const noexcept { return opened_; }
  std::uint64_t refused() const noexcept { return refused_; }

  static constexpr std::size_t max_flows = 4096;

  struct Key {
    core::Ip src;
    core::Ip dst;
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
  Flow* by_id(core::StreamCarrier* c, core::StreamId id);
  using Id = std::pair<core::StreamCarrier*, core::StreamId>;

  // What lwIP reports, through the plain functions in Lwip (lwip_callbacks.hpp).
  struct Lwip;
  bool on_accept(tcp_pcb* pcb);
  void on_app_data(Flow* f, const pbuf* p);
  void on_app_fin(Flow* f);
  void on_app_took(Flow* f, std::size_t n);
  void on_app_gone(Flow* f);
  void to_app(const pbuf* p);

  Output out_;
  core::StreamCarrier* carrier_ = nullptr;
  Choose choose_;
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
