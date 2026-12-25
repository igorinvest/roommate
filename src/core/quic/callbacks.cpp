#include "callbacks.hpp"

#include "core/base/crypto.hpp"

namespace roommate::core::quic {

namespace {

Conn::Impl& of(void* user) { return *static_cast<Conn::Impl*>(user); }

int quic_result(bool ok) { return ok ? 0 : NGTCP2_ERR_CALLBACK_FAILURE; }
int h3_result(bool ok) { return ok ? 0 : NGHTTP3_ERR_CALLBACK_FAILURE; }

int handshake_completed(ngtcp2_conn*, void* u) { return quic_result(of(u).on_handshake_done()); }

int recv_stream_data(ngtcp2_conn*, std::uint32_t flags, std::int64_t sid, std::uint64_t, const std::uint8_t* data,
                     std::size_t len, void* u, void*) {
  return quic_result(of(u).on_stream_bytes(sid, {data, len}, (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0));
}

int acked_stream_data_offset(ngtcp2_conn*, std::int64_t sid, std::uint64_t, std::uint64_t len, void* u, void*) {
  return quic_result(of(u).on_stream_acked(sid, len));
}

int stream_close(ngtcp2_conn*, std::uint32_t flags, std::int64_t sid, std::uint64_t code, void* u, void*) {
  const bool has_code = (flags & NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET) != 0;
  return quic_result(of(u).on_stream_closed(sid, has_code ? code : NGHTTP3_H3_NO_ERROR));
}

int stream_reset(ngtcp2_conn*, std::int64_t sid, std::uint64_t, std::uint64_t, void* u, void*) {
  return quic_result(of(u).on_stream_reset(sid));
}

int extend_max_remote_streams_bidi(ngtcp2_conn*, std::uint64_t max, void* u) {
  of(u).on_max_streams(max);
  return 0;
}

int extend_max_stream_data(ngtcp2_conn*, std::int64_t sid, std::uint64_t, void* u, void*) {
  return quic_result(of(u).on_stream_room(sid));
}

int get_new_connection_id(ngtcp2_conn*, ngtcp2_cid* cid, ngtcp2_stateless_reset_token* token, std::size_t len,
                          void* u) {
  return quic_result(of(u).new_cid(*cid, *token, len));
}

int remove_connection_id(ngtcp2_conn*, const ngtcp2_cid* cid, void* u) {
  of(u).retire_cid(*cid);
  return 0;
}

int recv_datagram(ngtcp2_conn*, std::uint32_t, const std::uint8_t* data, std::size_t len, void* u) {
  of(u).on_dgram({data, len});
  return 0;
}

void quic_rand(std::uint8_t* dest, std::size_t len, const ngtcp2_rand_ctx*) { crypto::random_bytes({dest, len}); }

int h3_acked_stream_data(nghttp3_conn*, std::int64_t sid, std::uint64_t len, void* u, void*) {
  of(u).on_h3_acked(sid, len);
  return 0;
}

int h3_recv_data(nghttp3_conn*, std::int64_t sid, const std::uint8_t* data, std::size_t len, void* u, void*) {
  of(u).on_h3_data(sid, {data, len});
  return 0;
}

int h3_deferred_consume(nghttp3_conn*, std::int64_t sid, std::size_t n, void* u, void*) {
  of(u).consume(sid, n);
  return 0;
}

int h3_recv_header(nghttp3_conn*, std::int64_t sid, std::int32_t token, nghttp3_rcbuf* name, nghttp3_rcbuf* value,
                   std::uint8_t, void* u, void*) {
  of(u).on_header(sid, token, rcbuf_view(name), rcbuf_view(value));
  return 0;
}

int h3_end_headers(nghttp3_conn*, std::int64_t sid, int, void* u, void*) {
  of(u).on_headers_done(sid);
  return 0;
}

int h3_end_stream(nghttp3_conn*, std::int64_t sid, void* u, void*) {
  of(u).on_h3_end(sid);
  return 0;
}

int h3_stop_sending(nghttp3_conn*, std::int64_t sid, std::uint64_t code, void* u, void*) {
  return h3_result(of(u).stop_reading(sid, code));
}

int h3_reset_stream(nghttp3_conn*, std::int64_t sid, std::uint64_t code, void* u, void*) {
  return h3_result(of(u).stop_writing(sid, code));
}

nghttp3_ssize h3_read_data(nghttp3_conn*, std::int64_t sid, nghttp3_vec* vec, std::size_t veccnt, std::uint32_t* pflags,
                           void* u, void*) {
  return of(u).read(sid, vec, veccnt, pflags);
}

void h3_rand(std::uint8_t* dest, std::size_t len) { crypto::random_bytes({dest, len}); }

}

ngtcp2_callbacks quic_callbacks(bool is_server) {
  ngtcp2_callbacks c{};
  if (is_server) {
    c.recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
  } else {
    c.client_initial = ngtcp2_crypto_client_initial_cb;
    c.recv_retry = ngtcp2_crypto_recv_retry_cb;
  }
  c.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
  c.handshake_completed = handshake_completed;
  c.encrypt = ngtcp2_crypto_encrypt_cb;
  c.decrypt = ngtcp2_crypto_decrypt_cb;
  c.hp_mask = ngtcp2_crypto_hp_mask_cb;
  c.recv_stream_data = recv_stream_data;
  c.acked_stream_data_offset = acked_stream_data_offset;
  c.stream_close = stream_close;
  c.rand = quic_rand;
  c.remove_connection_id = remove_connection_id;
  c.update_key = ngtcp2_crypto_update_key_cb;
  c.stream_reset = stream_reset;
  c.extend_max_remote_streams_bidi = extend_max_remote_streams_bidi;
  c.extend_max_stream_data = extend_max_stream_data;
  c.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
  c.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
  c.recv_datagram = recv_datagram;
  c.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
  c.get_new_connection_id2 = get_new_connection_id;
  c.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
  return c;
}

nghttp3_callbacks h3_callbacks() {
  nghttp3_callbacks c{};
  c.acked_stream_data = h3_acked_stream_data;
  c.recv_data = h3_recv_data;
  c.deferred_consume = h3_deferred_consume;
  c.recv_header = h3_recv_header;
  c.end_headers = h3_end_headers;
  c.end_stream = h3_end_stream;
  c.stop_sending = h3_stop_sending;
  c.reset_stream = h3_reset_stream;
  c.rand = h3_rand;
  return c;
}

nghttp3_data_reader body_reader() { return {h3_read_data}; }

ngtcp2_conn* conn_of(ngtcp2_crypto_conn_ref* ref) { return of(ref->user_data).conn; }

}
