#include "daemon.hpp"

namespace roommate::service {

Daemon::Daemon(core::Loop& loop, const Paths& paths)
    : controller_(loop, ProfileStore(paths.profile), paths.network_state,
                  {.state = [this](const State& s) { socket_->tell_watchers(state_event(s)); },
                   .services = [this](const auto& list) { socket_->tell_watchers(services_event(list)); }}) {}

std::expected<std::unique_ptr<Daemon>, std::string> Daemon::start(core::Loop& loop, const Paths& paths) {
  TunnelRun::clean_up_after_crash(paths.network_state);
  std::unique_ptr<Daemon> out(new Daemon(loop, paths));
  auto opened = ControlSocket::open(loop, paths.socket,
                                    {.answer = [self = out.get()](const Request& r) { return self->answer(r); }});
  if (!opened) {
    return std::unexpected(paths.socket.string() + ": " + opened.error());
  }
  out->socket_ = std::move(*opened);
  out->controller_.start_with_computer();
  return out;
}

std::vector<std::string> Daemon::answer(const Request& r) {
  if (r.command == Command::watch) {
    return {state_event(controller_.state()), services_event(controller_.services()), ok_reply(r.id)};
  }
  if (r.command == Command::log) {
    return {log_reply(r.id, controller_.log_lines())};
  }
  const auto done = controller_.handle(r);
  return {done ? ok_reply(r.id) : error_reply(r.id, done.error())};
}

}
