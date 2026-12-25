#include "net_helper.hpp"

#include <algorithm>
#include <map>
#include <optional>

namespace net_helper {

namespace {

struct Segment {
  std::uint16_t from;
  std::uint16_t to;
  std::uint32_t seq;
  View data;
};

std::uint32_t little32(View d) {
  return d[0] | (std::uint32_t{d[1]} << 8) | (std::uint32_t{d[2]} << 16) | (std::uint32_t{d[3]} << 24);
}

// Every TCP segment over IPv4 that carries data, in the order it was recorded.
std::vector<Segment> tcp_segments(View file) {
  if (file.size() < 24) {
    throw std::runtime_error("not a recording");
  }
  // Bytes before the IP header: Ethernet, "any" interface (Linux cooked), or none (raw IP).
  const auto link = little32(file.subspan(20));
  const std::size_t before_ip = link == 1 ? 14 : link == 113 ? 16 : 0;
  std::vector<Segment> out;
  for (std::size_t at = 24; at + 16 <= file.size();) {
    const std::size_t len = little32(file.subspan(at + 8));
    if (len > file.size() - at - 16) {
      break;  // the capture is still running: the last record may be half-written
    }
    const auto packet = file.subspan(at + 16, len);
    at += 16 + len;
    if (packet.size() < before_ip + 20) {
      continue;
    }
    const auto ip = packet.subspan(before_ip);
    const std::size_t ip_header = (ip[0] & 15u) * 4u;
    if (ip[0] >> 4 != 4 || ip[9] != 6 || ip.size() < ip_header + 20) {
      continue;
    }
    // Ethernet pads short packets, so the IP header says where the packet ends. With segmentation
    // offload it may say 0; then the recorded length is right.
    const std::size_t total = static_cast<std::size_t>((ip[2] << 8) | ip[3]);
    const auto tcp = ip.subspan(0, total >= ip_header + 20 ? std::min(total, ip.size()) : ip.size()).subspan(ip_header);
    const std::size_t tcp_header = (tcp[12] >> 4) * 4u;
    if (tcp.size() <= tcp_header) {
      continue;
    }
    Reader r(tcp);
    const auto from = r.u16();
    const auto to = r.u16();
    out.push_back({from, to, r.u32(), tcp.subspan(tcp_header)});
  }
  return out;
}

// The whole first message of the newest connection to the port. It is put together by sequence
// number: it may span packets, and any later packet may happen to start with the same byte.
std::optional<Bytes> first_hello(View file, std::uint16_t port) {
  std::vector<std::uint16_t> order;
  std::map<std::uint16_t, std::vector<Segment>> connections;
  for (const auto& s : tcp_segments(file)) {
    if (s.to == port) {
      auto& c = connections[s.from];
      if (c.empty()) {
        order.push_back(s.from);
      }
      c.push_back(s);
    }
  }
  for (auto client = order.rbegin(); client != order.rend(); ++client) {
    auto& segments = connections[*client];
    const auto base = segments.front().seq;
    const auto offset = [base](const Segment& s) { return static_cast<std::int32_t>(s.seq - base); };
    std::stable_sort(segments.begin(), segments.end(),
                     [&](const Segment& a, const Segment& b) { return offset(a) < offset(b); });
    const std::int64_t start = offset(segments.front());
    Bytes stream;
    for (const auto& s : segments) {
      const auto have = start + static_cast<std::int64_t>(stream.size());
      if (offset(s) > have) {
        break;
      }
      const auto known = static_cast<std::size_t>(have - offset(s));
      if (known < s.data.size()) {
        const auto fresh = s.data.subspan(known);
        stream.insert(stream.end(), fresh.begin(), fresh.end());
      }
    }
    if (stream.size() < 5 || stream[0] != 0x16) {
      continue;
    }
    const auto size = 5 + static_cast<std::size_t>((stream[3] << 8) | stream[4]);
    if (stream.size() >= size) {
      stream.resize(size);
      return stream;
    }
  }
  return std::nullopt;
}

// Random values that browsers mix in (RFC 8701); a fingerprint leaves them out.
bool is_grease(std::uint16_t v) { return (v & 0x0f0f) == 0x0a0a && (v >> 8) == (v & 0xff); }

std::vector<std::uint16_t> u16_list(View data) {
  std::vector<std::uint16_t> out;
  for (Reader r(data); !r.done();) {
    if (const auto v = r.u16(); !is_grease(v)) {
      out.push_back(v);
    }
  }
  return out;
}

std::string hex_list(const std::vector<std::uint16_t>& values) {
  std::string out;
  for (const auto v : values) {
    char text[8];
    std::snprintf(text, sizeof(text), "%s%04x", out.empty() ? "" : ",", v);
    out += text;
  }
  return out;
}

std::string short_hash(const std::string& text) {
  Sha256 sha;
  sha.add({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
  return sha.hex().substr(0, 12);
}

// JA4: a public way to sum up a ClientHello, used to tell which program sent it.
std::string ja4(View record) {
  Reader r(record);
  r.take(9 + 34);  // record and handshake headers, version, random
  r.take(r.u8());  // session ID
  auto ciphers = u16_list(r.take(r.u16()));
  r.take(r.u8());  // compression
  std::vector<std::uint16_t> extensions, signatures;
  bool has_name = false;
  bool tls13 = false;
  std::string alpn = "00";
  for (Reader e(r.take(r.u16())); !e.done();) {
    const auto type = e.u16();
    const auto value = e.take(e.u16());
    if (is_grease(type)) {
      continue;
    }
    extensions.push_back(type);
    Reader v(value);
    if (type == 0) {
      has_name = true;
    } else if (type == 13) {
      signatures = u16_list(v.take(v.u16()));
    } else if (type == 16) {
      v.u16();
      const auto first = v.take(v.u8());
      if (!first.empty()) {
        alpn = {static_cast<char>(first.front()), static_cast<char>(first.back())};
      }
    } else if (type == 43) {
      const auto versions = u16_list(v.take(v.u8()));
      tls13 = std::find(versions.begin(), versions.end(), 0x0304) != versions.end();
    }
  }
  char counts[16];
  std::snprintf(counts, sizeof(counts), "%02zu%02zu", ciphers.size(), extensions.size());
  std::sort(ciphers.begin(), ciphers.end());
  std::erase_if(extensions, [](std::uint16_t x) { return x == 0 || x == 16; });
  std::sort(extensions.begin(), extensions.end());
  return std::string("t") + (tls13 ? "13" : "12") + (has_name ? "d" : "i") + counts + alpn + "_" +
         short_hash(hex_list(ciphers)) + "_" + short_hash(hex_list(extensions) + "_" + hex_list(signatures));
}

// Sizes of the encrypted records in one direction. The recording may start inside a record, so look for
// the first place from which three whole records follow each other.
std::vector<std::size_t> record_sizes(const std::vector<Segment>& segments, bool up, std::uint16_t port) {
  Bytes stream;
  std::optional<std::uint32_t> next;
  for (const auto& s : segments) {
    if ((s.to == port) != up) {
      continue;
    }
    if (next && static_cast<std::int32_t>(s.seq - *next) < 0) {
      continue;  // sent again
    }
    stream.insert(stream.end(), s.data.begin(), s.data.end());
    next = s.seq + static_cast<std::uint32_t>(s.data.size());
  }
  for (std::size_t start = 0; start < std::min<std::size_t>(stream.size(), 20000); ++start) {
    std::vector<std::size_t> found;
    for (auto at = start;
         at + 5 <= stream.size() && stream[at] == 0x17 && stream[at + 1] == 3 && stream[at + 2] == 3;) {
      const auto n = static_cast<std::size_t>((stream[at + 3] << 8) | stream[at + 4]);
      if (at + 5 + n > stream.size()) {
        break;
      }
      found.push_back(n);
      at += 5 + n;
    }
    if (found.size() >= 3) {
      return found;
    }
  }
  return {};
}

}

int flight_sizes(const std::string& pcap, std::uint16_t port) {
  struct Flight {
    std::uint16_t client;
    int client_messages = 0;
    std::size_t bytes = 0;
  };
  const auto file = read_file(pcap);
  std::vector<Flight> flights;
  for (const auto& s : tcp_segments(file)) {
    const auto client = s.from == port ? s.to : s.from;
    auto f = std::find_if(flights.begin(), flights.end(), [client](const Flight& x) { return x.client == client; });
    if (f == flights.end()) {
      f = flights.insert(flights.end(), {client});
    }
    if (s.to == port) {
      ++f->client_messages;
    } else if (f->client_messages == 1) {
      f->bytes += s.data.size();
    }
  }
  for (const auto& f : flights) {
    std::printf("%u %zu\n", f.client, f.bytes);
  }
  return 0;
}

int mid_records(const std::string& pcap, std::uint16_t port, std::size_t low, std::size_t high) {
  const auto file = read_file(pcap);
  const auto segments = tcp_segments(file);
  bool ok = true;
  for (const bool up : {true, false}) {
    const auto sizes = record_sizes(segments, up, port);
    std::string in_range;
    std::size_t count = 0;
    for (const auto s : sizes) {
      if (s >= low && s <= high && ++count <= 20) {
        in_range += " " + std::to_string(s);
      }
    }
    std::printf("%s %zu records, %zu in range%s\n", up ? "up" : "down", sizes.size(), count, in_range.c_str());
    ok = ok && !sizes.empty() && count == 0;
  }
  return ok ? 0 : 1;
}

int same_ja4(const std::string& pcap, std::uint16_t port, const std::string& reference) {
  const auto hello = first_hello(read_file(pcap), port);
  if (!hello) {
    std::printf("no hello\n");
    return 2;
  }
  const auto ours = ja4(*hello);
  const auto expected = ja4(read_file(reference));
  std::printf("%s %s\n", ours.c_str(), expected.c_str());
  return ours == expected ? 0 : 1;
}

int replay_hello(const std::string& pcap, const std::string& ip, std::uint16_t port) {
  const auto hello = first_hello(read_file(pcap), port);
  if (!hello) {
    std::printf("no hello\n");
    return 2;
  }
  const auto s = tcp_connect(ip, port, 5);
  send(s.fd(), hello->data(), hello->size(), 0);
  std::uint8_t reply[5];
  const auto n = recv(s.fd(), reply, sizeof(reply), 0);
  for (ssize_t i = 0; i < n; ++i) {
    std::printf("%02x", reply[i]);
  }
  std::printf("\n");
  return n > 0 && reply[0] == 0x16 ? 0 : 1;
}

}
