#include "client/connection/ws_client.hpp"

#include <charconv>
#include <cstring>
#include <ctime>

#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include "core/base/base64.hpp"
#include "core/base/pin.hpp"
#include "core/base/text.hpp"
#include "core/base/crypto.hpp"
#include "core/reality/fingerprint.hpp"
#include "core/h2/h2.hpp"
#include "core/reality/reality.hpp"

namespace roommate::client {

namespace {

constexpr std::string_view ws_guid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

}

WsClient::WsClient(core::Loop& loop, WsTarget target, Callbacks cb, std::function<void(int)> protect)
    : loop_(loop), target_(std::move(target)), cb_(std::move(cb)), protect_(std::move(protect)),
      alive_(std::make_shared<bool>(true)) {
  if (target_.sni.empty()) {
    target_.sni = target_.host;
  }
}

WsClient::~WsClient() {
  *alive_ = false;
  cb_ = {};
  teardown();
}

core::Status WsClient::connect(core::Ipv4 addr) {
  if (state_ != State::idle) {
    return core::fail(core::Errc::invalid_argument);
  }
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(target_.port);
  sa.sin_addr.s_addr = htonl(addr.value);
  auto sock = core::TcpStream::connect(loop_, core::Address::from(reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)),
                                       [this](int status) { on_connected(status); }, protect_);
  if (!sock) {
    teardown();
    return core::fail(core::Errc::socket);
  }
  tcp_ = std::move(*sock);
  state_ = State::connecting;
  return {};
}

void WsClient::on_connected(int status) {
  if (status == UV_ECANCELED || state_ != State::connecting) {
    return;
  }
  if (status != 0) {
    fail(WsClose::connect_failed, status);
    return;
  }
  tcp_->read({[this](std::span<const std::uint8_t> d) { handle_bytes(d); },
              [this](int st) { fail(st == UV_EOF ? WsClose::remote : WsClose::io, st); }},
             read_buf_);
#ifdef TCP_NOTSENT_LOWAT
  {
    // Unsent bytes wait in the HTTP/2 session, where the tunnel goes first.
    const int lowat = core::h2::socket_unsent;
    if (const int fd = tcp_->fd(); fd >= 0) {
      (void)::setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &lowat, sizeof lowat);
    }
  }
#endif
  if (!target_.tls) {
    state_ = State::upgrading;
    send_upgrade();
    return;
  }
  if (target_.reality) {
    if (!setup_reality()) {
      fail(WsClose::tls_failed, 2);
      return;
    }
    state_ = State::tls;
    drive_tls();
    return;
  }
  ctx_ = SSL_CTX_new(TLS_method());
  if (ctx_ == nullptr || !core::fingerprint::configure_ctx(ctx_, core::fingerprint::HelloProfile::chrome_websocket)) {
    fail(WsClose::tls_failed, 1);
    return;
  }
  SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
  if (!target_.pin.empty()) {
    if (!core::accept_only(ctx_, target_.pin)) {
      fail(WsClose::tls_failed, 1);
      return;
    }
  } else if (!target_.ca_file.empty()) {
    if (SSL_CTX_load_verify_locations(ctx_, target_.ca_file.c_str(), nullptr) != 1) {
      fail(WsClose::tls_failed, 1);
      return;
    }
  } else {
    SSL_CTX_set_default_verify_paths(ctx_);
  }
  ssl_ = SSL_new(ctx_);
  if (ssl_ == nullptr || !core::fingerprint::configure_ssl(ssl_, core::fingerprint::HelloProfile::chrome_websocket)) {
    fail(WsClose::tls_failed, 1);
    return;
  }
  if (core::sendable_name(target_.sni)) {
    SSL_set_tlsext_host_name(ssl_, target_.sni.c_str());
  }
  X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl_), target_.sni.c_str(), target_.sni.size());
  rbio_ = BIO_new(BIO_s_mem());
  wbio_ = BIO_new(BIO_s_mem());
  SSL_set_bio(ssl_, rbio_, wbio_);
  SSL_set_connect_state(ssl_);
  state_ = State::tls;
  drive_tls();
}

void WsClient::handle_bytes(std::span<const std::uint8_t> in) {
  if (!target_.tls) {
    handle_plain(in);
    return;
  }
  BIO_write(rbio_, in.data(), static_cast<int>(in.size()));
  if (state_ == State::tls) {
    drive_tls();
    if (state_ == State::tls) {
      return;
    }
  }
  std::array<std::uint8_t, 16384> plain{};
  auto alive = alive_;
  for (;;) {
    if (!*alive || ssl_ == nullptr) {
      return;
    }
    int r = SSL_read(ssl_, plain.data(), static_cast<int>(plain.size()));
    if (r > 0) {
      handle_plain(std::span(plain.data(), static_cast<std::size_t>(r)));
      continue;
    }
    int err = SSL_get_error(ssl_, r);
    if (err == SSL_ERROR_WANT_READ) {
      break;
    }
    if (err == SSL_ERROR_ZERO_RETURN) {
      fail(WsClose::remote, 0);
      return;
    }
    fail(WsClose::tls_failed, err);
    return;
  }
  flush_tls();
}

void WsClient::drive_tls() {
  int r = SSL_do_handshake(ssl_);
  flush_tls();
  if (r == 1) {
    if (target_.reality) {
      start_h2();
      return;
    }
    state_ = State::upgrading;
    send_upgrade();
    return;
  }
  int err = SSL_get_error(ssl_, r);
  if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
    fail(WsClose::tls_failed, static_cast<int>(ERR_get_error() & 0xfff));
  }
}

void WsClient::flush_tls() {
  if (wbio_ == nullptr) {
    return;
  }
  const std::uint8_t* data = nullptr;
  std::size_t len = 0;
  if (BIO_mem_contents(wbio_, &data, &len) == 1 && len > 0) {
    write_raw(std::span(data, len));
    BIO_reset(wbio_);
  }
}

void WsClient::write_raw(std::span<const std::uint8_t> bytes) {
  if (tcp_ == nullptr) {
    return;
  }
  const auto n = bytes.size();
  pending_write_bytes_ += n;
  const bool queued = tcp_->write(bytes, [this, n](int status) {
    pending_write_bytes_ -= n;
    if (status < 0 && status != UV_ECANCELED) {
      fail(WsClose::io, status);
      return;
    }
    drained();
  });
  if (!queued) {
    pending_write_bytes_ -= n;
    fail(WsClose::io, UV_EIO);
  }
}

void WsClient::write_plain(std::span<const std::uint8_t> bytes) {
  if (!target_.tls) {
    write_raw(bytes);
    return;
  }
  if (ssl_ == nullptr) {
    return;
  }
  SSL_write(ssl_, bytes.data(), static_cast<int>(bytes.size()));
  flush_tls();
}

void WsClient::send_upgrade() {
  auto raw = core::crypto::random_array<16>();
  key_ = core::base64::encode(raw);
  std::string host = target_.sni;
  if (target_.port != 443) {
    host += ':' + std::to_string(target_.port);
  }
  std::string req = "GET " + target_.path + " HTTP/1.1\r\nHost: " + host +
                    "\r\nConnection: Upgrade\r\nPragma: no-cache\r\nCache-Control: no-cache\r\nUpgrade: "
                    "websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " +
                    key_ + "\r\n\r\n";
  write_plain(core::crypto::bytes(req));
}

void WsClient::handle_plain(std::span<const std::uint8_t> in) {
  if (target_.reality) {
    h2_input(in);
    return;
  }
  in_.insert(in_.end(), in.begin(), in.end());
  if (state_ == State::upgrading) {
    if (!parse_upgrade()) {
      return;
    }
  }
  if (state_ == State::open || state_ == State::closing) {
    parse_frames();
  }
}

bool WsClient::parse_upgrade() {
  const std::string_view text(reinterpret_cast<const char*>(in_.data()), in_.size());
  auto end = text.find("\r\n\r\n");
  if (end == std::string_view::npos) {
    if (in_.size() > 16384) {
      fail(WsClose::upgrade_failed, 1);
    }
    return false;
  }
  const auto head = text.substr(0, end);
  if (head.substr(0, 12) != "HTTP/1.1 101") {
    // The status, for a web server that answered something else.
    int status = 0;
    if (head.starts_with("HTTP/1.") && head.size() >= 12) {
      (void)std::from_chars(head.data() + 9, head.data() + 12, status);
    }
    fail(WsClose::upgrade_failed, status >= 100 ? status : 2);
    return false;
  }
  std::array<std::uint8_t, SHA_DIGEST_LENGTH> sha{};
  const std::string accept_src = key_ + std::string(ws_guid);
  SHA1(reinterpret_cast<const std::uint8_t*>(accept_src.data()), accept_src.size(), sha.data());
  const std::string expect = core::base64::encode(sha);
  bool accept_ok = false;
  std::size_t pos = head.find("\r\n");
  while (pos != std::string_view::npos && pos < head.size()) {
    auto next = head.find("\r\n", pos + 2);
    auto line = head.substr(pos + 2, next == std::string_view::npos ? std::string_view::npos : next - pos - 2);
    auto colon = line.find(':');
    if (colon != std::string_view::npos && core::ascii_lower(line.substr(0, colon)) == "sec-websocket-accept") {
      auto v = line.substr(colon + 1);
      while (!v.empty() && v.front() == ' ') {
        v.remove_prefix(1);
      }
      accept_ok = v == expect;
    }
    pos = next;
  }
  if (!accept_ok) {
    fail(WsClose::upgrade_failed, 3);
    return false;
  }
  in_.erase(in_.begin(), in_.begin() + static_cast<std::ptrdiff_t>(end + 4));
  auto alive = alive_;
  start_h2();
  return *alive && state_ == State::open;
}

void WsClient::parse_frames() {
  auto alive = alive_;
  std::size_t off = 0;
  while (*alive && (state_ == State::open || state_ == State::closing)) {
    const std::size_t avail = in_.size() - off;
    if (avail < 2) {
      break;
    }
    const std::uint8_t b0 = in_[off];
    const std::uint8_t b1 = in_[off + 1];
    const bool fin = (b0 & 0x80) != 0;
    const std::uint8_t opcode = b0 & 0x0f;
    if ((b0 & 0x70) != 0 || (b1 & 0x80) != 0) {
      fail(WsClose::protocol, 1);
      return;
    }
    std::uint64_t len = b1 & 0x7f;
    std::size_t hdr = 2;
    if (len == 126) {
      if (avail < 4) {
        break;
      }
      len = (std::uint64_t{in_[off + 2]} << 8) | in_[off + 3];
      hdr = 4;
    } else if (len == 127) {
      if (avail < 10) {
        break;
      }
      len = 0;
      for (int i = 0; i < 8; ++i) {
        len = (len << 8) | in_[off + 2 + static_cast<std::size_t>(i)];
      }
      hdr = 10;
    }
    if (len > max_message) {
      fail(WsClose::protocol, 2);
      return;
    }
    if (avail < hdr + len) {
      break;
    }
    const auto payload = std::span<const std::uint8_t>(in_.data() + off + hdr, static_cast<std::size_t>(len));
    off += hdr + static_cast<std::size_t>(len);
    if (opcode >= 0x8) {
      if (!fin || len > 125) {
        fail(WsClose::protocol, 3);
        return;
      }
      if (opcode == 0x9) {
        send_frame(0xA, payload);
      } else if (opcode == 0x8) {
        int code = payload.size() >= 2 ? (payload[0] << 8) | payload[1] : 1005;
        if (state_ == State::open) {
          send_frame(0x8, payload.first(std::min<std::size_t>(payload.size(), 2)));
        }
        fail(WsClose::remote, code);
        return;
      }
      continue;
    }
    if (opcode == 0x0) {
      if (message_opcode_ == 0) {
        fail(WsClose::protocol, 4);
        return;
      }
    } else if (opcode == 0x1 || opcode == 0x2) {
      if (message_opcode_ != 0) {
        fail(WsClose::protocol, 5);
        return;
      }
      message_opcode_ = opcode;
      message_.clear();
    } else {
      fail(WsClose::protocol, 6);
      return;
    }
    if (message_.size() + payload.size() > max_message) {
      fail(WsClose::protocol, 7);
      return;
    }
    if (fin && message_.empty()) {
      const auto op = message_opcode_;
      message_opcode_ = 0;
      ws_message(op, payload);
      continue;
    }
    message_.insert(message_.end(), payload.begin(), payload.end());
    if (fin) {
      const auto op = message_opcode_;
      message_opcode_ = 0;
      auto m = std::move(message_);
      message_.clear();
      ws_message(op, m);
    }
  }
  if (*alive && off > 0) {
    in_.erase(in_.begin(), in_.begin() + static_cast<std::ptrdiff_t>(off));
  }
}

bool WsClient::send_frame(std::uint8_t opcode, std::span<const std::uint8_t> payload) {
  if ((state_ != State::open && !(state_ == State::closing && opcode == 0x8)) || tcp_ == nullptr) {
    return false;
  }
  std::vector<std::uint8_t> f;
  f.reserve(payload.size() + 14);
  f.push_back(static_cast<std::uint8_t>(0x80 | opcode));
  const std::size_t n = payload.size();
  if (n < 126) {
    f.push_back(static_cast<std::uint8_t>(0x80 | n));
  } else if (n <= 0xffff) {
    f.push_back(0x80 | 126);
    f.push_back(static_cast<std::uint8_t>(n >> 8));
    f.push_back(static_cast<std::uint8_t>(n));
  } else {
    f.push_back(0x80 | 127);
    for (int i = 7; i >= 0; --i) {
      f.push_back(static_cast<std::uint8_t>(static_cast<std::uint64_t>(n) >> (8 * i)));
    }
  }
  auto mask = core::crypto::random_array<4>();
  f.insert(f.end(), mask.begin(), mask.end());
  const std::size_t base = f.size();
  f.resize(base + n);
  for (std::size_t i = 0; i < n; ++i) {
    f[base + i] = payload[i] ^ mask[i & 3];
  }
  write_plain(f);
  return true;
}

bool WsClient::send_text(std::string_view text) {
  if (state_ != State::open || !h2_) {
    return false;
  }
  std::vector<std::uint8_t> out;
  core::capsule::append_header(out, control_type(), text.size());
  out.insert(out.end(), text.begin(), text.end());
  return h2_->send(out);
}

bool WsClient::send_binary(std::span<const std::uint8_t> data) {
  if (state_ != State::open || !h2_ || pending_write_bytes_ + h2_->queued() > max_buffered) {
    return false;
  }
  return h2_->send(data);
}

std::uint64_t WsClient::control_type() const noexcept {
  return target_.reality ? target_.reality->control_type : core::capsule::default_control_type;
}

void WsClient::h2_output(std::span<const std::uint8_t> out) {
  if (target_.reality) {
    write_plain(out);
    return;
  }
  while (!out.empty()) {
    const auto n = std::min(out.size(), message_chunk);
    if (!send_frame(0x2, out.first(n))) {
      return;
    }
    out = out.subspan(n);
  }
}

void WsClient::drained() {
  if (state_ == State::open && h2_ && pending_write_bytes_ < core::h2::carrier_backlog / 2) {
    h2_->resume();
  }
}

void WsClient::ws_message(std::uint8_t opcode, std::span<const std::uint8_t> payload) {
  if (opcode != 0x2) {
    fail(WsClose::protocol, 10);
    return;
  }
  h2_input(payload);
}

void WsClient::close(std::uint16_t code) {
  if (target_.reality) {
    if (state_ == State::open && ssl_ != nullptr) {
      SSL_shutdown(ssl_);
      flush_tls();
    }
    fail(WsClose::local, code);
    return;
  }
  if (state_ == State::open) {
    const std::array<std::uint8_t, 2> c = {static_cast<std::uint8_t>(code >> 8), static_cast<std::uint8_t>(code)};
    state_ = State::closing;
    send_frame(0x8, c);
  }
  fail(WsClose::local, code);
}

void WsClient::fail(WsClose why, int detail) {
  if (state_ == State::closed) {
    return;
  }
  state_ = State::closed;
  teardown();
  if (cb_.on_close) {
    auto cb = std::move(cb_.on_close);
    cb_ = {};
    cb(why, detail);
  }
}

void WsClient::teardown() {
  h2_.reset();
  tcp_.reset();
  pending_write_bytes_ = 0;
  if (ssl_ != nullptr) {
    SSL_free(ssl_);
    ssl_ = nullptr;
    rbio_ = nullptr;
    wbio_ = nullptr;
  }
  if (ctx_ != nullptr) {
    SSL_CTX_free(ctx_);
    ctx_ = nullptr;
  }
}

namespace {

int client_index() {
  static const int idx = SSL_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr);
  return idx;
}

}

int WsClient::on_session_id(SSL*, const std::uint8_t* priv, const std::uint8_t* pub, std::uint8_t* sid,
                            std::size_t len, void* arg) {
  auto* self = static_cast<WsClient*>(arg);
  if (len != 32 || !self->target_.reality) {
    return 0;
  }
  core::reality::Key p{}, share{};
  std::memcpy(p.data(), priv, p.size());
  std::memcpy(share.data(), pub, share.size());
  self->secrets_ = core::reality::derive(p, self->target_.reality->server_pub, share);
  std::fill(p.begin(), p.end(), std::uint8_t{0});
  if (!self->secrets_) {
    return 0;
  }
  const auto now = static_cast<std::uint32_t>(std::time(nullptr));
  const auto sealed = core::reality::seal(
      *self->secrets_, share,
      core::reality::Stamp{core::reality::stamp_version, now, self->target_.reality->short_id});
  std::memcpy(sid, sealed.data(), sealed.size());
  return 1;
}

bool WsClient::setup_reality() {
  ctx_ = SSL_CTX_new(TLS_method());
  if (ctx_ == nullptr) {
    return false;
  }
  if (!core::fingerprint::configure_ctx(ctx_, core::fingerprint::HelloProfile::chrome)) {
    return false;
  }
  ssl_ = SSL_new(ctx_);
  if (ssl_ == nullptr || !core::fingerprint::configure_ssl(ssl_, core::fingerprint::HelloProfile::chrome)) {
    return false;
  }
  SSL_set_tlsext_host_name(ssl_, target_.sni.c_str());
  SSL_set_ex_data(ssl_, client_index(), this);
  SSL_set_client_session_id_cb(ssl_, &WsClient::on_session_id, this);
  SSL_set_custom_verify(ssl_, SSL_VERIFY_PEER, [](SSL* ssl, std::uint8_t* alert) -> ssl_verify_result_t {
    auto* self = static_cast<WsClient*>(SSL_get_ex_data(ssl, client_index()));
    const STACK_OF(CRYPTO_BUFFER)* chain = SSL_get0_peer_certificates(ssl);
    if (self == nullptr || !self->secrets_ || chain == nullptr || sk_CRYPTO_BUFFER_num(chain) < 1) {
      *alert = SSL_AD_BAD_CERTIFICATE;
      return ssl_verify_invalid;
    }
    const CRYPTO_BUFFER* leaf = sk_CRYPTO_BUFFER_value(chain, 0);
    if (!core::reality::verify_cert(std::span(CRYPTO_BUFFER_data(leaf), CRYPTO_BUFFER_len(leaf)), *self->secrets_)) {
      *alert = SSL_AD_BAD_CERTIFICATE;
      return ssl_verify_invalid;
    }
    return ssl_verify_ok;
  });
  rbio_ = BIO_new(BIO_s_mem());
  wbio_ = BIO_new(BIO_s_mem());
  SSL_set_bio(ssl_, rbio_, wbio_);
  SSL_set_connect_state(ssl_);
  return true;
}

void WsClient::start_h2() {
  reader_ = std::make_shared<core::capsule::StreamReader>(max_message);
  core::h2::Http2Callbacks cb;
  cb.send = [this](std::span<const std::uint8_t> out) { h2_output(out); };
  cb.send_room = [this]() -> std::size_t {
    return pending_write_bytes_ < core::h2::carrier_backlog ? core::h2::carrier_backlog - pending_write_bytes_ : 0;
  };
  cb.on_response = [this](int status) {
    if (status < 200 || status >= 300) {
      fail(WsClose::refused, status);
    }
  };
  cb.on_body = [this](std::span<const std::uint8_t> body) { on_body(body); };
  cb.on_end = [this] { fail(WsClose::remote, 0); };
  cb.on_connect_response = [this](std::int32_t id, int status) {
    if (scb_.on_response) {
      scb_.on_response(id, status);
    }
  };
  cb.on_stream_data = [this](std::int32_t id, std::span<const std::uint8_t> d) {
    if (scb_.on_data) {
      scb_.on_data(id, d);
    }
  };
  cb.on_stream_fin = [this](std::int32_t id) {
    if (scb_.on_fin) {
      scb_.on_fin(id);
    }
  };
  cb.on_stream_closed = [this](std::int32_t id) {
    if (scb_.on_closed) {
      scb_.on_closed(id);
    }
  };
  cb.on_stream_writable = [this](std::int32_t id) {
    if (scb_.on_writable) {
      scb_.on_writable(id);
    }
  };
  core::h2::Http2Request req{"CONNECT", std::string(core::h2::connect_ip_protocol), "https", target_.sni,
                        std::string(core::h2::connect_ip_path)};
  // The request goes out with the connection preface; the login rides in its body right away, without
  // waiting for the server's SETTINGS or response (both ends are ours).
  state_ = State::open;
  // Downloads are the bulk: large receive windows keep a lossy long path full. Bytes are taken
  // (consumed) as soon as lwIP accepts them, so the windows rarely fill in practice.
  core::h2::Http2Settings hs;
  hs.window = 32u << 20;
  hs.stream_window = 8u << 20;
  hs.stream_padding = stream_padding_;
  hs.padding_type = padding_type_;
  auto s = core::h2::Http2Session::client(std::move(cb), std::move(req), hs);
  if (!s) {
    fail(WsClose::tls_failed, 3);
    return;
  }
  if (state_ != State::open) {
    return;
  }
  h2_ = std::move(*s);
  if (cb_.on_open) {
    cb_.on_open();
  }
}

core::Result<std::int32_t> WsClient::open_stream(std::string_view authority) {
  if (state_ != State::open || !h2_) {
    return core::fail(core::Errc::closed);
  }
  return h2_->open(authority);
}

bool WsClient::stream_write(std::int32_t id, std::span<const std::uint8_t> data) {
  return state_ == State::open && h2_ && h2_->write(id, data);
}

void WsClient::stream_finish(std::int32_t id) {
  if (state_ == State::open && h2_) {
    h2_->finish(id);
  }
}

void WsClient::stream_reset(std::int32_t id) {
  if (state_ == State::open && h2_) {
    h2_->reset(id);
  }
}

void WsClient::stream_consumed(std::int32_t id, std::size_t n) {
  if (state_ == State::open && h2_) {
    h2_->consumed(id, n);
  }
}

void WsClient::h2_input(std::span<const std::uint8_t> in) {
  if (state_ != State::open || !h2_) {
    return;
  }
  auto alive = alive_;
  if (!h2_->feed(in) && *alive && state_ == State::open) {
    fail(WsClose::protocol, 9);
  }
}

void WsClient::on_body(std::span<const std::uint8_t> in) {
  if (state_ != State::open || !reader_) {
    return;
  }
  auto alive = alive_;
  auto reader = reader_;
  const auto control = control_type();
  auto st = reader->feed(in, [&](core::capsule::View v, std::span<const std::uint8_t> raw) -> core::Status {
    if (v.type == control) {
      if (cb_.on_text) {
        cb_.on_text(std::string_view(reinterpret_cast<const char*>(v.value.data()), v.value.size()));
      }
    } else if (cb_.on_binary) {
      cb_.on_binary(raw);
    }
    if (!*alive || state_ != State::open) {
      return core::fail(core::Errc::closed);
    }
    return {};
  });
  if (!st && *alive && state_ == State::open) {
    fail(WsClose::protocol, 8);
  }
}

}
