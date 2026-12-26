#include "config/config_text.hpp"

#include <algorithm>
#include <array>

namespace roommated {

namespace {

constexpr std::array docs{
    // Ways in: a switch each.
    SettingText{"reality.enabled", "REALITY", "website",
                "Clients connect as if they were visiting another website, and the server answers as that site to "
                "everyone else. Needs no domain or certificate of your own.",
                "", ""},
    SettingText{"websocket.enabled", "WebSocket", "website",
                "Without REALITY: an ordinary HTTPS connection on a hidden path. Works with your web server and its "
                "certificate, or on its own, even without a domain.",
                "", ""},
    SettingText{"websocket.certificate", "Where it comes from", "website",
                "Used by WebSocket and QUIC. Web server in front: nginx or Caddy has the certificate for your domain. "
                "Made by Roommate: no domain needed; links carry the certificate's fingerprint. My own files: a "
                "certificate and key you upload. Changing it means new links for everyone.",
                "web-server,roommate,files", ""},
    SettingText{"quic.enabled", "QUIC", "website",
                "A faster path for WebSocket clients over UDP. They fall back to WebSocket by themselves when it does "
                "not get through. Uses the server's certificate (see Website); behind a web server, Roommate finds the "
                "website's and keeps a "
                "copy up to date.",
                "", ""},

    SettingText{"relay.enabled", "Relay for browsers", "advanced",
                "Lets a browser use the server as an encrypted proxy, without the app. Needs a domain and a "
                "certificate from a public authority. Uses the same address and port as WebSocket.",
                "", ""},

    SettingText{"reality.target", "Website's address", "advanced",
                "Where the website visitors see is, as host:port. Choosing it in Website fills this in; change it only "
                "when the same site moves.",
                "", ""},
    SettingText{
        "reality.server_names", "Site names", "website",
        "The names clients use when they connect; the first goes into their links. Usually just the name of the "
        "website above. Changing it means new links for everyone.",
        "", ""},
    SettingText{"reality.listen", "REALITY address and port", "advanced",
                "Where the server takes REALITY clients, usually 0.0.0.0:443. Changing the port means new links for "
                "everyone.",
                "", ""},
    SettingText{
        "reality.shaping", "Hide traffic patterns", "",
        "Pads and spaces out traffic so it does not show the rhythm of a VPN. Costs a little speed; turn it off "
        "only to measure.",
        "reality,off", ""},
    SettingText{"reality.max_time_diff_s", "Clock tolerance", "",
                "How far a device's clock may be off. Devices with a wrong clock beyond this cannot connect.", "",
                "seconds"},
    SettingText{"reality.private_key", "Server key", "",
                "The secret key clients' links are made for. A new key means new links for everyone. Make one with "
                "roommated --reality-keygen.",
                "", ""},
    SettingText{"reality.short_ids", "Short IDs", "",
                "Extra codes a client must know, up to 16 hexadecimal digits each. The first goes into links.", "", ""},
    SettingText{"reality.congestion", "Congestion control", "",
                "How the server paces its TCP connections. BBR is faster on long and lossy routes.", "bbr,cubic,system",
                ""},

    SettingText{"websocket.domain", "Domain", "website",
                "The server's name, which must point to this server. Without a web server in front it may be empty: "
                "links then use the server's address. Changing it means new links for everyone.",
                "", ""},
    SettingText{"websocket.path", "Hidden path", "",
                "The address on your site where the VPN answers; every other path gets Not Found. A long random path "
                "is best. Changing it means new links for everyone.",
                "", ""},
    SettingText{"websocket.address", "WebSocket address and port", "advanced",
                "Without a web server in front: where Roommate takes clients, usually 0.0.0.0:443. REALITY cannot "
                "share the port: with both on, "
                "use another, such as 0.0.0.0:8443. Changing the port means new links for everyone.",
                "", ""},
    SettingText{"websocket.listen", "Web server passes clients to", "",
                "Where your web server sends the hidden path: unix:/path or address:port.", "", ""},
    SettingText{"websocket.cert", "Certificate file", "website",
                "The certificate with its full chain (PEM), on the server. Behind a web server: for QUIC only, when "
                "Roommate cannot find the website's certificate itself.",
                "", ""},
    SettingText{"websocket.key", "Certificate key file", "website",
                "The private key of that certificate (PEM), on the server.", "", ""},
    SettingText{"websocket.congestion", "Congestion control", "",
                "How the server paces its TCP connections. BBR is faster on long and lossy routes.", "bbr,cubic,system",
                ""},

    SettingText{"quic.listen", "Address and port", "", "Where the server takes QUIC, usually 0.0.0.0:443 (UDP).", "",
                ""},
    SettingText{"quic.public_port", "Public port", "",
                "Only when a firewall maps another UDP port to this server: the port clients should use.", "", ""},
    SettingText{"quic.retry_min_s", "Retry after", "",
                "How long a client stays on WebSocket before trying QUIC again after it failed.", "", "seconds"},

    SettingText{
        "routing.mode", "Send through the VPN", "traffic",
        "listed: only the services in the catalog (see Services); everything else goes directly. full: all "
        "traffic. With listed, the server carries nothing else, whatever a user picks in the app. New links start "
        "with this.",
        "listed,full", ""},
    SettingText{
        "tunnel.dns", "DNS servers", "traffic",
        "Where names are looked up while connected, such as 1.1.1.1. With listed, clients ask Roommate, which asks "
        "the first of these; with full, clients ask them directly.",
        "", ""},
    SettingText{
        "routing.resolver", "Server's DNS server", "",
        "The DNS server Roommate uses to look up the catalog's names. Empty: the first of the DNS servers above.", "",
        ""},

    SettingText{"tunnel.pool", "Address range", "advanced",
                "The private network inside the VPN; each device gets an address from it. Change it only if it clashes "
                "with a network your users are on.",
                "", ""},
    SettingText{"tunnel.mtu", "Packet size", "",
                "The largest packet inside the tunnel. Lower it only if some sites hang while others work.", "",
                "bytes"},
    SettingText{"tunnel.ipv6", "IPv6", "",
                "Whether devices get IPv6 through the VPN. Needs a server that has IPv6 itself; without it they get "
                "IPv4 only.",
                "", ""},
    SettingText{"tunnel.interface", "Interface name", "", "The name of the server's tunnel network interface.", "", ""},
    SettingText{"routing.fake_range", "Address range for listed names", "",
                "Addresses the server hands out for the catalog's names. It must not overlap the address range above.",
                "", ""},

    SettingText{"tunnel.blocked_ports", "Blocked ports", "traffic",
                "Ports no device may connect to (TCP and UDP). 25 is mail delivery: closed, the server cannot be used "
                "to send spam. Mail apps use other ports. Empty: none.",
                "", ""},
    SettingText{
        "tunnel.only_allowed_ports", "Allow only chosen ports", "traffic",
        "Closes every port that is not in the list of allowed ports. Apps that need another one, such as games or some "
        "calls, stop working while connected.",
        "", ""},
    SettingText{"tunnel.allowed_ports", "Allowed ports", "traffic",
                "Single ports or ranges, such as 443 or 5228-5230. The list to start with covers websites, mail apps, "
                "notifications and calls. Name lookups and ping always work. Blocked ports stay blocked.",
                "", ""},
    SettingText{"tunnel.streams", "Faster connections", "advanced",
                "Clients send each connection on its own instead of as packets, which is much faster on lossy "
                "networks. Turn off only to find a problem.",
                "", ""},
    SettingText{"tunnel.max_devices", "Devices per user", "advanced",
                "How many devices one user may have connected at once. One more is refused; the others stay connected.",
                "", ""},
    SettingText{"tunnel.max_streams", "Connections per device", "",
                "How many connections one device may have open at once.", "", ""},

    SettingText{"log.level", "Log detail", "advanced",
                "How much the server writes to its log. debug is for finding problems; info is right otherwise.",
                "debug,info,warn,error", ""},
    SettingText{"log.stats_interval_s", "Counters every", "",
                "How often the server writes its traffic counters to the log; 0 turns them off.", "", "seconds"},
    SettingText{"log.format", "Format", "", "text for reading; kv for scripts that parse the log.", "text,kv", ""},

    SettingText{"server.users", "Users file", "", "Where the users and their keys are kept.", "", ""},
    SettingText{
        "server.certificate", "Roommate's certificate", "",
        "Where the certificate Roommate makes is kept, with its key. A new one means new links for everyone who "
        "connects with it.",
        "", ""},
    SettingText{"server.usage", "Traffic record", "",
                "Where the server keeps each user's traffic, for this month and in all; empty turns it off.", "", ""},
    SettingText{"server.control", "Control socket", "",
                "The local socket commands use to apply changes at once, without a restart; empty turns it off.", "",
                ""},
    SettingText{"routing.catalog", "Catalog file", "", "The list of services and their names (catalog.toml).", "", ""},
    SettingText{"routing.ranges", "Downloaded ranges", "", "Where the services' downloaded address ranges are saved.",
                "", ""},
    SettingText{"routing.ripe_url", "Range source", "",
                "Where address ranges are downloaded from; {asn} is replaced by the network's number.", "", ""},
    SettingText{"routing.lists_url", "Community lists", "",
                "Where the sites of services that follow a community list are downloaded from.", "", ""},
    SettingText{"routing.sources_ca", "Certificates for downloads", "",
                "Trusted certificates for downloads; empty: the system's.", "", ""},
};

}

std::span<const SettingText> setting_texts() { return docs; }

const SettingText* find_text(std::string_view key) {
  const auto* it = std::find_if(docs.begin(), docs.end(), [&](const SettingText& d) { return d.key == key; });
  return it == docs.end() ? nullptr : &*it;
}

}
