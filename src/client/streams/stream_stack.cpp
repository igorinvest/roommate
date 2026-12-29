#include "client/streams/stream_stack.hpp"

#include <algorithm>
#include <cstring>
#include <optional>

extern "C" {
#include "lwip/init.h"
#include "lwip/ip.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
}

#include "client/streams/lwip_callbacks.hpp"
#include "core/wire/packet.hpp"

namespace roommate::client {

namespace {

using std::chrono::steady_clock;

constexpr std::uint8_t tcp_syn = 0x02;
constexpr std::uint8_t tcp_rst_flag = 0x04;
constexpr std::uint8_t tcp_ack = 0x10;
constexpr auto handshake_limit = std::chrono::seconds(30);

std::uint16_t be16(const std::uint8_t* p) { return static_cast<std::uint16_t>((p[0] << 8) | p[1]); }
std::uint32_t be32(const std::uint8_t* p) {
  return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | p[3];
}

ip_addr_t to_lwip(const core::Ip& a) {
  ip_addr_t out;
  if (a.is_v4()) {
    IP_SET_TYPE_VAL(out, IPADDR_TYPE_V4);
    ip4_addr_set_u32(ip_2_ip4(&out), lwip_htonl(a.v4().value));
  } else {
    const auto b = a.v6().bytes();
    IP_SET_TYPE_VAL(out, IPADDR_TYPE_V6);
    std::memcpy(ip_2_ip6(&out)->addr, b.data(), b.size());
    ip6_addr_clear_zone(ip_2_ip6(&out));
  }
  return out;
}

core::Ip from_lwip(const ip_addr_t& a) {
  if (IP_IS_V4_VAL(a)) {
    return core::Ipv4{lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(&a)))};
  }
  std::array<std::uint8_t, 16> b{};
  std::memcpy(b.data(), ip_2_ip6(&a)->addr, b.size());
  return core::Ipv6::from_bytes(b);
}

// Where the TCP segment of an IP packet is.
struct Segment {
  std::size_t at = 0;
  std::size_t end = 0;
};

bool is_tcp(std::span<const std::uint8_t> p) {
  if (p.size() >= 20 && (p[0] >> 4) == 4) {
    return p[9] == core::packet::proto_tcp;
  }
  const auto payload = core::packet::payload_v6(p);
  return payload && payload->protocol == core::packet::proto_tcp;
}

// Empty for a malformed or fragmented one.
std::optional<Segment> segment(std::span<const std::uint8_t> p) {
  Segment s;
  if ((p[0] >> 4) == 4) {
    s = {(p[0] & 0x0f) * 4u, be16(p.data() + 2)};
    if (s.at < 20 || (be16(p.data() + 6) & 0x3fff) != 0) {
      return std::nullopt;
    }
  } else {
    s = {core::packet::payload_v6(p)->at, 40u + be16(p.data() + 4)};
    if (s.at != 40) {
      return std::nullopt;
    }
  }
  return s.end <= p.size() && s.end >= s.at + 20 ? std::optional(s) : std::nullopt;
}

bool g_lwip_ready = false;
bool g_stack_alive = false;

err_t netif_init_cb(struct netif* nif) {
  nif->name[0] = 'r';
  nif->name[1] = 'm';
  return ERR_OK;
}

}

// One TCP flow from an app on this machine. Its life: pending (SYN held, CONNECT sent), accepting
// (server connected, SYN given to lwIP, waiting for the app's ACK), open (lwIP pcb), closing (pcb
// handed back to lwIP after both FINs, waiting for the stream to close).
struct StreamStack::Flow {
  enum class State : std::uint8_t { pending, accepting, open, closing };

  Key key;
  State state = State::pending;
  core::StreamCarrier* carrier = nullptr;
  core::StreamId id = -1;
  std::uint32_t syn_seq = 0;
  std::vector<std::uint8_t> syn;
  bool fed = false;
  tcp_pcb* pcb = nullptr;
  steady_clock::time_point born = steady_clock::now();

  // Server to app: bytes not yet taken by lwIP.
  std::vector<std::uint8_t> down;
  std::size_t down_off = 0;
  bool down_fin = false;
  bool fin_sent = false;

  // App to server: bytes given to the stream but not yet acknowledged to lwIP (tcp_recved), held
  // while the stream is paused so the app's window closes.
  std::size_t unacked = 0;
  bool paused = false;
  bool up_fin = false;

  bool stream_closed = false;
  bool kill = false;
};

core::Result<std::unique_ptr<StreamStack>> StreamStack::create(core::Loop& loop, Output out, unsigned mtu) {
  if (g_stack_alive || mtu < 576 || mtu > 65535) {
    return core::fail(core::Errc::invalid_argument);
  }
  std::unique_ptr<StreamStack> s(new StreamStack(loop, std::move(out)));
  if (!s->start(mtu)) {
    return core::fail(core::Errc::io);
  }
  return s;
}

StreamStack::StreamStack(core::Loop& loop, Output out) : out_(std::move(out)), timer_(loop) {}

bool StreamStack::start(unsigned mtu) {
  if (!g_lwip_ready) {
    lwip_init();
    g_lwip_ready = true;
  }
  netif_ = std::make_unique<struct netif>();
  ip4_addr_t addr;
  ip4_addr_t mask;
  ip4_addr_t gw;
  IP4_ADDR(&addr, 10, 255, 255, 254);
  IP4_ADDR(&mask, 255, 255, 255, 255);
  ip4_addr_set_zero(&gw);
  if (netif_add(netif_.get(), &addr, &mask, &gw, this, netif_init_cb, ip_input) == nullptr) {
    netif_.reset();
    return false;
  }
  netif_->output = &Lwip::output;
  netif_->output_ip6 = &Lwip::output6;
  netif_->mtu = static_cast<u16_t>(mtu);
  netif_set_default(netif_.get());
  netif_set_link_up(netif_.get());
  netif_set_up(netif_.get());

  tcp_pcb* l = tcp_new_ip_type(IPADDR_TYPE_ANY);
  if (l == nullptr) {
    return false;
  }
  if (tcp_bind(l, IP_ANY_TYPE, 0) != ERR_OK) {
    tcp_abort(l);
    return false;
  }
  listener_ = tcp_listen(l);
  if (listener_ == nullptr) {
    tcp_abort(l);
    return false;
  }
  Lwip::listen(listener_, this);
  g_stack_alive = true;

  timer_.start(std::chrono::milliseconds(250), std::chrono::milliseconds(250), [this] {
    in_lwip_ = true;
    sys_check_timeouts();
    in_lwip_ = false;
    sweep();
    settle();
  });
  return true;
}

StreamStack::~StreamStack() {
  timer_.stop();
  carrier_ = nullptr;
  abort_all();
  if (listener_ != nullptr) {
    Lwip::listen(listener_, nullptr);
    tcp_close(listener_);
  }
  if (netif_) {
    netif_set_down(netif_.get());
    netif_remove(netif_.get());
  }
  if (listener_ != nullptr) {
    g_stack_alive = false;
  }
}

bool StreamStack::input(std::span<const std::uint8_t> packet) {
  if (!is_tcp(packet)) {
    return false;
  }
  const auto tcp = segment(packet);
  if (!tcp) {
    return true;  // malformed or fragmented TCP: dropped, never sent raw
  }
  packet = packet.first(tcp->end);
  const auto* t = packet.data() + tcp->at;
  Key key;
  key.src = *core::packet::src(packet);
  key.dst = *core::packet::dst(packet);
  key.sport = be16(t);
  key.dport = be16(t + 2);
  const std::uint8_t flags = t[13];

  auto it = flows_.find(key);
  const bool fresh_syn = (flags & tcp_syn) != 0 && (flags & (tcp_ack | tcp_rst_flag)) == 0;
  if (!fresh_syn) {
    if (it == flows_.end()) {
      return false;
    }
    if (it->second->state != Flow::State::pending) {
      feed(packet);
    }
    settle();
    return true;
  }

  if (it != flows_.end()) {
    Flow* f = it->second.get();
    if (f->state == Flow::State::pending) {
      f->syn.assign(packet.begin(), packet.end());  // a retransmit: the newest copy is answered
      return true;
    }
    if (f->state == Flow::State::accepting || f->pcb != nullptr) {
      feed(packet);
      settle();
      return true;
    }
    f->kill = true;  // the app reused the tuple of a flow that is winding down
    check(f);
  }

  const auto way = choose_ ? choose_(key) : std::optional(Way{carrier_, core::Destination{key.dst, key.dport}});
  if (!way || way->carrier == nullptr) {
    return false;
  }
  auto f = std::make_unique<Flow>();
  f->key = key;
  f->syn_seq = be32(t + 4);
  if (flows_.size() >= max_flows) {
    ++refused_;
    refuse_syn(*f);
    return true;
  }
  f->syn.assign(packet.begin(), packet.end());
  auto id = way->carrier->open(way->to.str());
  if (!id) {
    ++refused_;
    refuse_syn(*f);
    return true;
  }
  ++opened_;
  f->carrier = way->carrier;
  f->id = *id;
  ids_[{f->carrier, f->id}] = f.get();
  flows_[key] = std::move(f);
  settle();
  return true;
}

void StreamStack::feed(std::span<const std::uint8_t> packet) {
  pbuf* p = pbuf_alloc(PBUF_RAW, static_cast<u16_t>(packet.size()), PBUF_RAM);
  if (p == nullptr) {
    return;
  }
  pbuf_take(p, packet.data(), static_cast<u16_t>(packet.size()));
  const bool outer = !in_lwip_;
  in_lwip_ = true;
  if (netif_->input(p, netif_.get()) != ERR_OK) {
    pbuf_free(p);
  }
  if (outer) {
    in_lwip_ = false;
  }
}

void StreamStack::refuse_syn(const Flow& f) {
  const ip_addr_t local = to_lwip(f.key.dst);
  const ip_addr_t remote = to_lwip(f.key.src);
  tcp_rst_netif(netif_.get(), 0, f.syn_seq + 1, &local, &remote, f.key.dport, f.key.sport);
}

StreamStack::Flow* StreamStack::by_id(core::StreamCarrier* c, core::StreamId id) {
  auto it = ids_.find({c, id});
  return it == ids_.end() ? nullptr : it->second;
}

void StreamStack::on_response(core::StreamCarrier* c, core::StreamId id, int status) {
  Flow* f = by_id(c, id);
  if (f == nullptr || f->state != Flow::State::pending) {
    return;
  }
  if (status >= 200 && status < 300) {
    f->state = Flow::State::accepting;
    check(f);
  } else {
    ++refused_;
    ids_.erase({c, id});
    f->stream_closed = true;  // the session cancels a refused CONNECT itself
    f->kill = true;
    check(f);
  }
  settle();
}

void StreamStack::on_data(core::StreamCarrier* c, core::StreamId id, std::span<const std::uint8_t> data) {
  Flow* f = by_id(c, id);
  if (f == nullptr || f->down_fin || data.empty()) {
    return;
  }
  f->down.insert(f->down.end(), data.begin(), data.end());
  pump(f);
  settle();
}

void StreamStack::on_fin(core::StreamCarrier* c, core::StreamId id) {
  Flow* f = by_id(c, id);
  if (f == nullptr || f->down_fin) {
    return;
  }
  f->down_fin = true;
  pump(f);
  settle();
}

void StreamStack::on_closed(core::StreamCarrier* c, core::StreamId id) {
  Flow* f = by_id(c, id);
  if (f == nullptr) {
    return;
  }
  ids_.erase({c, id});
  f->stream_closed = true;
  if (!(f->down_fin && f->up_fin)) {
    f->kill = true;  // reset, or refused before an answer
  }
  check(f);
  settle();
}

void StreamStack::on_writable(core::StreamCarrier* c, core::StreamId id) {
  Flow* f = by_id(c, id);
  if (f == nullptr || !f->paused) {
    return;
  }
  f->paused = false;
  ack(f);
  settle();
}

void StreamStack::ack(Flow* f) {
  if (f->pcb == nullptr) {
    f->unacked = 0;
    return;
  }
  while (f->unacked > 0) {
    const auto n = static_cast<u16_t>(std::min<std::size_t>(f->unacked, 0xffff));
    tcp_recved(f->pcb, n);
    f->unacked -= n;
  }
}

void StreamStack::pump(Flow* f) {
  if (f->pcb == nullptr) {
    return;
  }
  while (f->down_off < f->down.size()) {
    const std::size_t room = tcp_sndbuf(f->pcb);
    if (room == 0) {
      break;
    }
    const std::size_t n = std::min({room, f->down.size() - f->down_off, std::size_t{0xffff}});
    if (tcp_write(f->pcb, f->down.data() + f->down_off, static_cast<u16_t>(n), TCP_WRITE_FLAG_COPY) != ERR_OK) {
      break;
    }
    f->down_off += n;
  }
  if (f->down_off == f->down.size()) {
    std::vector<std::uint8_t>().swap(f->down);
    f->down_off = 0;
  } else if (f->down_off > 65536 && f->down_off * 2 > f->down.size()) {
    f->down.erase(f->down.begin(), f->down.begin() + static_cast<std::ptrdiff_t>(f->down_off));
    f->down_off = 0;
  }
  if (f->down.empty() && f->down_fin && !f->fin_sent && f->pcb != nullptr) {
    if (tcp_shutdown(f->pcb, 0, 1) == ERR_OK) {
      f->fin_sent = true;
    }
  }
  if (f->pcb != nullptr) {
    tcp_output(f->pcb);
  }
  if (f->fin_sent && f->up_fin) {
    check(f);
  }
}

namespace {

// lwIP keeps a closed connection for two minutes, for stray packets of a real network, and would refuse a new
// one from the same port. The app has started that new one, so the old one is over (RFC 1122, 4.2.2.13).
void forget_closed(const StreamStack::Key& key) {
  const ip_addr_t app = to_lwip(key.src);
  const ip_addr_t site = to_lwip(key.dst);
  for (tcp_pcb* list : {tcp_tw_pcbs, tcp_active_pcbs}) {
    for (tcp_pcb* pcb = list; pcb != nullptr; pcb = pcb->next) {
      if (pcb->remote_port == key.sport && pcb->local_port == key.dport && ip_addr_eq(&pcb->remote_ip, &app) &&
          ip_addr_eq(&pcb->local_ip, &site)) {
        tcp_abort(pcb);
        return;
      }
    }
  }
}

}

// Ends what can be ended now. Inside lwIP it only notes the flow for settle().
void StreamStack::check(Flow* f) {
  if (in_lwip_) {
    later_.push_back(f->key);
    return;
  }
  if (f->kill) {
    drop(f);
    return;
  }
  if (f->state == Flow::State::accepting && !f->fed) {
    f->fed = true;
    auto syn = std::move(f->syn);
    f->syn.clear();
    forget_closed(f->key);
    feed(syn);
    return;
  }
  if (f->state == Flow::State::open && f->pcb != nullptr && f->up_fin && f->fin_sent) {
    ack(f);  // tcp_close resets a connection whose data was not all acknowledged
    tcp_pcb* pcb = f->pcb;
    f->pcb = nullptr;
    Lwip::detach(pcb);
    if (tcp_close(pcb) != ERR_OK) {
      tcp_abort(pcb);
    }
    f->state = Flow::State::closing;
  }
  if (f->state == Flow::State::closing && f->stream_closed) {
    erase(f);
  }
}

void StreamStack::settle() {
  while (!in_lwip_ && !later_.empty()) {
    auto keys = std::move(later_);
    later_.clear();
    for (const auto& k : keys) {
      auto it = flows_.find(k);
      if (it != flows_.end()) {
        check(it->second.get());
      }
    }
  }
}

// Ends the flow at once: the app gets a RST, the stream is reset.
void StreamStack::drop(Flow* f) {
  if (f->pcb != nullptr) {
    tcp_pcb* pcb = f->pcb;
    f->pcb = nullptr;
    Lwip::detach(pcb);
    tcp_abort(pcb);
  } else if (f->state == Flow::State::pending) {
    refuse_syn(*f);
  }
  // A SYN already given to lwIP (accepting) has a pcb we do not hold: the app's ACK finds no flow and
  // on_accept aborts it.
  if (!f->stream_closed && f->id >= 0) {
    ids_.erase({f->carrier, f->id});
    f->stream_closed = true;
    if (f->carrier != nullptr) {
      f->carrier->reset(f->id);
    }
  }
  erase(f);
}

void StreamStack::erase(Flow* f) {
  if (f->id >= 0) {
    auto it = ids_.find({f->carrier, f->id});
    if (it != ids_.end() && it->second == f) {
      ids_.erase(it);
    }
  }
  flows_.erase(f->key);
}

// The carrier's streams are gone with its connection: nothing to reset, the apps get a RST.
void StreamStack::remove_carrier(core::StreamCarrier* carrier) {
  if (carrier == nullptr) {
    return;
  }
  if (carrier_ == carrier) {
    carrier_ = nullptr;
  }
  std::vector<std::unique_ptr<Flow>> gone;
  for (auto it = flows_.begin(); it != flows_.end();) {
    if (it->second->carrier == carrier) {
      gone.push_back(std::move(it->second));
      it = flows_.erase(it);
    } else {
      ++it;
    }
  }
  std::erase_if(ids_, [carrier](const auto& e) { return e.first.first == carrier; });
  for (auto& f : gone) {
    if (f->pcb != nullptr) {
      Lwip::detach(f->pcb);
      tcp_abort(f->pcb);
      f->pcb = nullptr;
    } else if (f->state == Flow::State::pending) {
      refuse_syn(*f);
    }
  }
}

void StreamStack::abort_all() {
  auto flows = std::move(flows_);
  flows_.clear();
  ids_.clear();
  later_.clear();
  for (auto& [k, f] : flows) {
    if (f->pcb != nullptr) {
      Lwip::detach(f->pcb);
      tcp_abort(f->pcb);
      f->pcb = nullptr;
    } else if (f->state == Flow::State::pending) {
      refuse_syn(*f);
    }
  }
}

void StreamStack::sweep() {
  const auto now = steady_clock::now();
  std::vector<Key> stale;
  for (auto& [k, f] : flows_) {
    if ((f->state == Flow::State::pending || f->state == Flow::State::accepting) && now - f->born > handshake_limit) {
      stale.push_back(k);
    } else if (f->state == Flow::State::closing && now - f->born > handshake_limit && f->stream_closed) {
      stale.push_back(k);
    }
  }
  for (const auto& k : stale) {
    auto it = flows_.find(k);
    if (it != flows_.end()) {
      it->second->kill = true;
      check(it->second.get());
    }
  }
}

// lwIP has the app's answer to its SYN: the connection is open. False when no flow waits for it.
bool StreamStack::on_accept(tcp_pcb* pcb) {
  Key k;
  k.src = from_lwip(pcb->remote_ip);
  k.dst = from_lwip(pcb->local_ip);
  k.sport = pcb->remote_port;
  k.dport = pcb->local_port;
  auto it = flows_.find(k);
  if (it == flows_.end() || it->second->state != Flow::State::accepting) {
    tcp_abort(pcb);
    return false;
  }
  Flow* f = it->second.get();
  f->pcb = pcb;
  f->state = Flow::State::open;
  Lwip::attach(pcb, f);
  tcp_nagle_disable(pcb);
  pump(f);
  if (f->stream_closed) {
    check(f);
  }
  return true;
}

void StreamStack::on_app_data(Flow* f, const pbuf* p) {
  const std::size_t len = p->tot_len;
  if (f->stream_closed || f->up_fin || f->carrier == nullptr) {
    tcp_recved(f->pcb, static_cast<u16_t>(len));
    f->kill = true;
    check(f);
    return;
  }
  ibuf_.resize(len);
  pbuf_copy_partial(p, ibuf_.data(), static_cast<u16_t>(len), 0);
  f->unacked += len;
  if (!f->carrier->write(f->id, ibuf_)) {
    f->paused = true;
  }
  if (!f->paused) {
    ack(f);
  }
}

void StreamStack::on_app_fin(Flow* f) {
  if (!f->up_fin) {
    f->up_fin = true;
    if (!f->stream_closed && f->carrier != nullptr) {
      f->carrier->finish(f->id);
    }
  }
  check(f);
}

// The app has the bytes. Only now does the server get to send more: what waits in lwIP counts too, so an
// app that stops reading holds no more than its stream's window.
void StreamStack::on_app_took(Flow* f, std::size_t n) {
  if (!f->stream_closed && f->carrier != nullptr) {
    f->carrier->consumed(f->id, n);
  }
  pump(f);
}

void StreamStack::on_app_gone(Flow* f) {
  f->pcb = nullptr;  // lwIP has freed it
  f->kill = true;
  check(f);
}

void StreamStack::to_app(const pbuf* p) {
  obuf_.resize(p->tot_len);
  pbuf_copy_partial(p, obuf_.data(), p->tot_len, 0);
  if (out_) {
    out_(obuf_);
  }
}

}
