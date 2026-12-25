#pragma once

#include "conn_impl.hpp"

namespace roommate::core::quic {

// What the QUIC libraries need to call a connection. They are C and take only plain functions, so each function
// here passes its call on to the Conn::Impl they were given; what happens then is decided there.
ngtcp2_callbacks quic_callbacks(bool is_server);
nghttp3_callbacks h3_callbacks();
// Where HTTP/3 gets the bytes of a stream from.
nghttp3_data_reader body_reader();
ngtcp2_conn* conn_of(ngtcp2_crypto_conn_ref* ref);

}
