#include "server/fronts/listener_options.hpp"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include "core/h2/h2.hpp"
#include "server/server_core.hpp"

namespace roommate::server {

void set_listener_options([[maybe_unused]] ServerCore& server, [[maybe_unused]] int fd,
                          [[maybe_unused]] const std::string& congestion) {
#ifdef TCP_CONGESTION
  if (!congestion.empty() && ::setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, congestion.data(),
                                          static_cast<socklen_t>(congestion.size())) != 0) {
    server.log(log::Level::warn, log::Event::congestion_unavailable, {});
  }
#endif
#ifdef TCP_NOTSENT_LOWAT
  const int lowat = core::h2::socket_unsent;
  (void)::setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &lowat, sizeof lowat);
#endif
}

}
