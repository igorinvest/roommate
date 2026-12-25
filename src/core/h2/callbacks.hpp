#pragma once

#include "session_impl.hpp"

namespace roommate::core::h2 {

// What nghttp2 needs to call a session. It is C and takes only plain functions, so each function here passes its
// call on to the Http2Session::Impl it was given; what happens then is decided there.
void set_callbacks(nghttp2_session_callbacks* c);
// Where nghttp2 gets the bytes of a stream from.
nghttp2_data_provider2 body_provider();

}
