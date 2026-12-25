#include "client/close_reason.hpp"

namespace roommate::client {

namespace {

std::string not_a_websocket(int status) {
  const auto code = " (" + std::to_string(status) + ").";
  if (status == 404) {
    return "The server has nothing at the address in this profile" + code +
           " It is not set up for WebSocket, or the import link is out of date. Tell whoever runs the server.";
  }
  if (status >= 502 && status <= 504) {
    return "The server's website works, but Roommate behind it does not answer" + code +
           " Tell whoever runs the server.";
  }
  return "The server's website answered instead of Roommate" + (status >= 100 ? code : ".") +
         " Its web server is not set up to pass WebSocket on. Tell whoever runs the server.";
}

}

std::string close_text(WsClose why, int detail) {
  switch (why) {
    case WsClose::connect_failed: return "The server cannot be reached. Check your internet connection.";
    case WsClose::tls_failed:
      return "No secure connection to the server: its certificate was not accepted, or this network interferes.";
    case WsClose::upgrade_failed: return not_a_websocket(detail);
    case WsClose::protocol: return "The server's answer could not be understood.";
    case WsClose::remote: return "The server closed the connection.";
    case WsClose::io: return "The connection was lost.";
    case WsClose::refused: return "Roommate on the server refused the connection (" + std::to_string(detail) + ").";
    case WsClose::none:
    case WsClose::local: break;
  }
  return {};
}

}
