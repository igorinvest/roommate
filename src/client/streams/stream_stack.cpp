#include "client/streams/stream_stack.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

extern "C" {
#include "lwip/init.h"
#include "lwip/ip4.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
}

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
  StreamCarrier* carrier = nullptr;
  std::int64_t id = -1;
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
  if (netif_add(netif_.get(), &addr, &mask, &gw, this, netif_init_cb, ip4_input) == nullptr) {
    netif_.reset();
    return false;
  }
  netif_->output = &StreamStack::netif_output;
  netif_->mtu = static_cast<u16_t>(mtu);
  netif_set_default(netif_.get());
  netif_set_link_up(netif_.get());
  netif_set_up(netif_.get());

  tcp_pcb* l = tcp_new();
  if (l == nullptr) {
    return false;
  }
  if (tcp_bind(l, IP_ADDR_ANY, 0) != ERR_OK) {
    tcp_abort(l);
    return false;
  }
  listener_ = tcp_listen(l);
  if (listener_ == nullptr) {
    tcp_abort(l);
    return false;
  }
  tcp_arg(listener_, this);
  tcp_accept(listener_, &StreamStack::on_accept);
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
    tcp_arg(listener_, nullptr);
    tcp_accept(listener_, nullptr);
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
  const auto* p = packet.data();
  if (packet.size() < 20 || (p[0] >> 4) != 4 || p[9] != 6) {
    return false;
  }
  const std::size_t ihl = (p[0] & 0x0f) * 4u;
  const std::size_t total = be16(p + 2);
  if (ihl < 20 || total > packet.size() || total < ihl + 20 || (be16(p + 6) & 0x3fff) != 0) {
    return true;  // malformed or fragmented TCP: dropped, never sent raw
  }
  packet = packet.first(total);
  const auto* t = p + ihl;
  Key key;
  std::memcpy(&key.src, p + 12, 4);
  std::memcpy(&key.dst, p + 16, 4);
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

  if (carrier_ == nullptr) {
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
  char authority[32];
  std::snprintf(authority, sizeof authority, "%u.%u.%u.%u:%u", p[16], p[17], p[18], p[19], key.dport);
  auto id = carrier_->open(authority);
  if (!id) {
    ++refused_;
    refuse_syn(*f);
    return true;
  }
  ++opened_;
  f->carrier = carrier_;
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
  ip_addr_t local;
  ip_addr_t remote;
  ip4_addr_set_u32(ip_2_ip4(&local), f.key.dst);
  ip4_addr_set_u32(ip_2_ip4(&remote), f.key.src);
  tcp_rst_netif(netif_.get(), 0, f.syn_seq + 1, &local, &remote, f.key.dport, f.key.sport);
}

StreamStack::Flow* StreamStack::by_id(StreamCarrier* c, std::int64_t id) {
  auto it = ids_.find({c, id});
  return it == ids_.end() ? nullptr : it->second;
}

void StreamStack::on_response(StreamCarrier* c, std::int64_t id, int status) {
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

void StreamStack::on_data(StreamCarrier* c, std::int64_t id, std::span<const std::uint8_t> data) {
  Flow* f = by_id(c, id);
  if (f == nullptr || f->down_fin || data.empty()) {
    return;
  }
  f->down.insert(f->down.end(), data.begin(), data.end());
  pump(f);
  settle();
}

void StreamStack::on_fin(StreamCarrier* c, std::int64_t id) {
  Flow* f = by_id(c, id);
  if (f == nullptr || f->down_fin) {
    return;
  }
  f->down_fin = true;
  pump(f);
  settle();
}

void StreamStack::on_closed(StreamCarrier* c, std::int64_t id) {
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

void StreamStack::on_writable(StreamCarrier* c, std::int64_t id) {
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
  std::size_t sent = 0;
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
    sent += n;
  }
  if (f->down_off == f->down.size()) {
    f->down.clear();
    f->down_off = 0;
  } else if (f->down_off > 65536 && f->down_off * 2 > f->down.size()) {
    f->down.erase(f->down.begin(), f->down.begin() + static_cast<std::ptrdiff_t>(f->down_off));
    f->down_off = 0;
  }
  if (sent > 0 && !f->stream_closed && f->carrier != nullptr) {
    f->carrier->consumed(f->id, sent);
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

void detach(tcp_pcb* pcb) {
  tcp_arg(pcb, nullptr);
  tcp_recv(pcb, nullptr);
  tcp_sent(pcb, nullptr);
  tcp_err(pcb, nullptr);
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
    feed(syn);
    return;
  }
  if (f->state == Flow::State::open && f->pcb != nullptr && f->up_fin && f->fin_sent) {
    ack(f);  // tcp_close resets a connection whose data was not all acknowledged
    tcp_pcb* pcb = f->pcb;
    f->pcb = nullptr;
    detach(pcb);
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
    detach(pcb);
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
void StreamStack::remove_carrier(StreamCarrier* carrier) {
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
      detach(f->pcb);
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
      detach(f->pcb);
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

err_t StreamStack::on_accept(void* arg, tcp_pcb* pcb, err_t err) {
  auto* self = static_cast<StreamStack*>(arg);
  if (self == nullptr || pcb == nullptr || err != ERR_OK) {
    return ERR_VAL;
  }
  Key k;
  k.src = ip4_addr_get_u32(ip_2_ip4(&pcb->remote_ip));
  k.dst = ip4_addr_get_u32(ip_2_ip4(&pcb->local_ip));
  k.sport = pcb->remote_port;
  k.dport = pcb->local_port;
  auto it = self->flows_.find(k);
  if (it == self->flows_.end() || it->second->state != Flow::State::accepting) {
    tcp_abort(pcb);
    return ERR_ABRT;
  }
  Flow* f = it->second.get();
  f->pcb = pcb;
  f->state = Flow::State::open;
  tcp_arg(pcb, f);
  tcp_recv(pcb, &StreamStack::on_recv);
  tcp_sent(pcb, &StreamStack::on_sent);
  tcp_err(pcb, &StreamStack::on_err);
  tcp_nagle_disable(pcb);
  self->pump(f);
  if (f->stream_closed) {
    self->check(f);
  }
  return ERR_OK;
}

namespace {
StreamStack* stack_of(tcp_pcb* pcb) {
  return pcb == nullptr ? nullptr : static_cast<StreamStack*>(netif_default != nullptr ? netif_default->state : nullptr);
}
}

err_t StreamStack::on_recv(void* arg, tcp_pcb* pcb, pbuf* p, err_t) {
  auto* f = static_cast<Flow*>(arg);
  StreamStack* self = stack_of(pcb);
  if (f == nullptr || self == nullptr) {
    if (p != nullptr) {
      tcp_recved(pcb, p->tot_len);
      pbuf_free(p);
    }
    return ERR_OK;
  }
  if (p == nullptr) {
    if (!f->up_fin) {
      f->up_fin = true;
      if (!f->stream_closed && f->carrier != nullptr) {
        f->carrier->finish(f->id);
      }
    }
    self->check(f);
    return ERR_OK;
  }
  const std::size_t len = p->tot_len;
  if (f->stream_closed || f->up_fin || f->carrier == nullptr) {
    tcp_recved(pcb, static_cast<u16_t>(len));
    pbuf_free(p);
    f->kill = true;
    self->check(f);
    return ERR_OK;
  }
  self->ibuf_.resize(len);
  pbuf_copy_partial(p, self->ibuf_.data(), static_cast<u16_t>(len), 0);
  pbuf_free(p);
  f->unacked += len;
  if (!f->carrier->write(f->id, self->ibuf_)) {
    f->paused = true;
  }
  if (!f->paused) {
    self->ack(f);
  }
  return ERR_OK;
}

err_t StreamStack::on_sent(void* arg, tcp_pcb* pcb, u16_t) {
  auto* f = static_cast<Flow*>(arg);
  StreamStack* self = stack_of(pcb);
  if (f != nullptr && self != nullptr) {
    self->pump(f);
  }
  return ERR_OK;
}

void StreamStack::on_err(void* arg, err_t) {
  auto* f = static_cast<Flow*>(arg);
  StreamStack* self = netif_default != nullptr ? static_cast<StreamStack*>(netif_default->state) : nullptr;
  if (f == nullptr || self == nullptr) {
    return;
  }
  f->pcb = nullptr;  // lwIP has freed it
  f->kill = true;
  self->check(f);
}

err_t StreamStack::netif_output(struct netif* nif, pbuf* p, const ip4_addr_t*) {
  auto* self = static_cast<StreamStack*>(nif->state);
  if (self == nullptr || p == nullptr) {
    return ERR_OK;
  }
  self->obuf_.resize(p->tot_len);
  pbuf_copy_partial(p, self->obuf_.data(), p->tot_len, 0);
  if (self->out_) {
    self->out_(self->obuf_);
  }
  return ERR_OK;
}

}
