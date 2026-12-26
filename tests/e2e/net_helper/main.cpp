// e2e helper: plays the parts of the internet that the suites need, and reads recorded traffic.
//
//   net_helper dns IP [NAME=ADDRESS...]              DNS server; prints each name it is asked for
//   net_helper udp-echo IP PORT
//   net_helper upload-sink IP PORT FILE              writes the SHA-256 of each upload to FILE
//   net_helper http-files IP PORT DIR                website; prints one line per request
//   net_helper https-files IP PORT DIR CERT KEY
//   net_helper resolve NAME [SERVER]                 prints the addresses, or "rcode=N"
//   net_helper resolve6 NAME [SERVER]                the same for IPv6 addresses
//   net_helper udp-probe IP PORT COUNT SIZE          prints "ANSWERED/COUNT"; fails below 98 %
//   net_helper connect IP PORT                       prints "connected" or why not
//   net_helper hold IP PORT PATH COUNT SECONDS       starts COUNT downloads and never reads them
//   net_helper in-prefix IP PREFIX
//   net_helper h3-get IP PORT PATH SECONDS           download over HTTP/3: size, speed and SHA-256
//   net_helper flight-sizes PCAP PORT                "CLIENT_PORT BYTES" of the server's first flight
//   net_helper mid-records PCAP PORT LOW HIGH        fails if a TLS record's size is in the range
//   net_helper same-ja4 PCAP PORT HELLO_FILE         compares the newest ClientHello with the file's
//   net_helper replay-hello PCAP IP PORT             sends that ClientHello again; prints the reply's start
//
// Exit codes: 0 yes, 1 no, 2 the question could not be asked.

#include "net_helper.hpp"

#include <charconv>
#include <csignal>

using namespace net_helper;

namespace {

template <typename T>
T number(const std::string& text) {
  T out{};
  const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
  if (ec != std::errc{} || end != text.data() + text.size()) {
    throw std::invalid_argument("not a number: " + text);
  }
  return out;
}

int run(const std::string& cmd, const std::vector<std::string>& a) {
  const auto port = [&](std::size_t i) { return number<std::uint16_t>(a[i]); };
  const auto n = a.size();
  if (cmd == "dns" && n >= 1) {
    return dns(a[0], {a.begin() + 1, a.end()});
  }
  if (cmd == "udp-echo" && n == 2) {
    return udp_echo(a[0], port(1));
  }
  if (cmd == "upload-sink" && n == 3) {
    return upload_sink(a[0], port(1), a[2]);
  }
  if (cmd == "http-files" && n == 3) {
    return http_files(a[0], port(1), a[2]);
  }
  if (cmd == "https-files" && n == 5) {
    return https_files(a[0], port(1), a[2], a[3], a[4]);
  }
  if (cmd == "resolve" && (n == 1 || n == 2)) {
    return resolve(a[0], n == 2 ? a[1] : "");
  }
  if (cmd == "resolve6" && (n == 1 || n == 2)) {
    return resolve(a[0], n == 2 ? a[1] : "", 28);
  }
  if (cmd == "udp-probe" && n == 4) {
    return udp_probe(a[0], port(1), number<std::uint32_t>(a[2]), number<std::size_t>(a[3]));
  }
  if (cmd == "connect" && n == 2) {
    return connect_once(a[0], port(1));
  }
  if (cmd == "hold" && n == 5) {
    return hold(a[0], port(1), a[2], number<int>(a[3]), number<int>(a[4]));
  }
  if (cmd == "in-prefix" && n == 2) {
    return in_prefix(a[0], a[1]);
  }
  if (cmd == "h3-get" && n == 4) {
    return h3_get(a[0], port(1), a[2], number<int>(a[3]));
  }
  if (cmd == "flight-sizes" && n == 2) {
    return flight_sizes(a[0], port(1));
  }
  if (cmd == "mid-records" && n == 4) {
    return mid_records(a[0], port(1), number<std::size_t>(a[2]), number<std::size_t>(a[3]));
  }
  if (cmd == "same-ja4" && n == 3) {
    return same_ja4(a[0], port(1), a[2]);
  }
  if (cmd == "replay-hello" && n == 3) {
    return replay_hello(a[0], a[1], port(2));
  }
  std::fprintf(stderr, "unknown command or wrong number of arguments: %s\n", cmd.c_str());
  return 2;
}

}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: net_helper COMMAND ...\n");
    return 2;
  }
  std::signal(SIGPIPE, SIG_IGN);
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  try {
    return run(argv[1], {argv + 2, argv + argc});
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s: %s\n", argv[1], e.what());
    return 2;
  }
}
