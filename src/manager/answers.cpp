#include "manager/answers.hpp"

namespace roommate::manager {

namespace {

ErrorKind error_kind(Fail f) {
  switch (f) {
    case Fail::server:
      return ErrorKind::server;
    case Fail::not_installed:
      return ErrorKind::not_installed;
    case Fail::needs_sudo:
      return ErrorKind::needs_sudo;
    case Fail::limited_key:
      return ErrorKind::limited_key;
    case Fail::unreadable:
      return ErrorKind::unreadable;
    case Fail::connection:
      return ErrorKind::connection;
  }
  return ErrorKind::unreadable;
}

}

ErrorOut error_out(const ManagerError& e) { return {error_kind(e.kind), e.key, e.message}; }

ErrorOut usage(std::string message) { return {ErrorKind::request, "", std::move(message)}; }

void Answers::news(std::string_view json) const {
  if (event_) {
    event_(json);
  }
}

void Answers::error(std::uint64_t id, const ErrorOut& e) const {
  news("{\"id\":" + std::to_string(id) + ",\"error\":" + to_json(e) + "}");
}

}
