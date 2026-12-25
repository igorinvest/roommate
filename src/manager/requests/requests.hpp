#pragma once

#include <map>
#include <string>

#include "manager/messages.hpp"

namespace roommate::manager {

// Requests by name. `Topic` is the class that answers them.
template <typename Topic>
using ServerHandlers = std::map<std::string, void (Topic::*)(const AppRequest&, const ServerRecord&), std::less<>>;

// Runs the handler of the request; false when it is not one of this topic's.
template <typename Topic>
bool dispatch(Topic& topic, const ServerHandlers<Topic>& handlers, const AppRequest& q, const ServerRecord& r) {
  const auto it = handlers.find(q.what);
  if (it == handlers.end()) {
    return false;
  }
  (topic.*it->second)(q, r);
  return true;
}

}
