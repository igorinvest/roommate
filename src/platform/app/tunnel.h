#pragma once

// A C interface to the Roommate client for the apps whose system hands them the packets: Apple's Network Extension
// (NEPacketTunnelProvider), where Swift calls it directly, and Android's VpnService (src/platform/android). Nothing
// here is a stable public API.
//
// Threads: rm_tunnel_run blocks the calling thread until the tunnel ends, and every callback runs
// on that thread. rm_tunnel_inbound, rm_tunnel_select, rm_tunnel_network_changed,
// rm_tunnel_woke and rm_tunnel_stop may be called from any thread while rm_tunnel_run is running, and also before it
// starts or after it returns (they are then ignored).
//
// Strings passed in are UTF-8 and copied. Strings returned with ownership are freed with
// rm_string_free. Strings handed to callbacks are valid only during the call.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rm_tunnel rm_tunnel;

typedef struct {
  const uint8_t* data;
  size_t length;
} rm_packet;

typedef struct {
  void* context;
  // Packets for the system (NEPacketTunnelFlow.writePackets).
  void (*write_packets)(void* context, const rm_packet* packets, size_t count);
  // Network settings for the tunnel as JSON:
  // {"address":"10.8.0.2","prefix":32,"mtu":1280,"dns":["10.8.0.1"],
  //  "routes":[{"address":"0.0.0.0","prefix":0}],"address6":"","routes6":[],"block_ipv6":true}
  // address6 is empty when the server gives no IPv6. With block_ipv6 the tunnel must take all IPv6 all the
  // same, so that it does not go around it; the client drops it.
  // Return 0 once they are applied (block until setTunnelNetworkSettings completes), non-zero on
  // failure.
  int (*apply_network)(void* context, const char* settings_json);
  // State changes: {"state":"connecting|connected|reconnecting|stopped","address":"10.8.0.2",
  // "transport":"quic|ws|reality","error":"","problem":"","attempt":0}. While reconnecting, problem says
  // why the last attempt failed, in words for the user, and attempt how many failed in a row.
  void (*status)(void* context, const char* status_json);
  // The server's service catalog: {"version":"...","services":[{"id":"...","name":"...",
  // "selected":true}]}. `selected` is the server's default, not this device's choice.
  void (*catalog)(void* context, const char* catalog_json);
  // The ways in the server has now, after each login: text to keep and to pass back as `ways`.
  void (*ways)(void* context, const char* ways);
  // One human-readable log line. level: 0 debug, 1 info, 2 warn, 3 error.
  void (*log)(void* context, int level, const char* line);
  // The IPv4 resolvers of the network the device is on now, without the tunnel's: fills `addresses` (as numbers,
  // 8.8.8.8 is 0x08080808) and returns how many. NULL where the client can find out itself (Apple).
  size_t (*system_dns)(void* context, uint32_t* addresses, size_t capacity);
} rm_callbacks;

typedef enum { RM_ROUTING_PROFILE = 0, RM_ROUTING_FULL = 1, RM_ROUTING_LISTED = 2 } rm_routing;

// How TCP connections travel: each as its own stream when the server offers that, or as packets in
// the tunnel. Everything else always goes as packets.
typedef enum { RM_PATH_PROFILE = 0, RM_PATH_STREAMS = 1, RM_PATH_TUNNEL = 2 } rm_path;

// What the app changes on top of the profile. Zero values keep the profile's choice.
typedef struct {
  rm_routing routing;
  // "reality" or "websocket": the way in to use, when the server has it. NULL keeps the profile's.
  const char* way;
  // The ways in the server told about last time (rm_callbacks.ways). NULL before the first
  // connection: the profile's own way in is used.
  const char* ways;
  // When has_services is non-zero, the chosen services replace the profile's list.
  int has_services;
  const char* const* services;
  size_t service_count;
  // Non-zero: only ask the server what it offers. rm_tunnel_run signs in, calls `ways` and `catalog`,
  // and returns, after this many seconds at the latest. There is no tunnel: apply_network and
  // write_packets are never called, so this also works outside the extension.
  unsigned ask_seconds;
  rm_path path;
  // Non-zero: stay on WebSocket even when the server offers QUIC.
  int no_quic;
} rm_options;

// Checks a profile (the client.toml text). Returns NULL when it is valid and sets *summary_json
// (if not NULL; `ways` as in rm_options) to
// {"server":"...","port":443,"way":"reality|websocket","ways":["reality","websocket"],
// "routing":"listed|full","path":"streams|tunnel","quic":true,"services":["..."]}, where server and port are those of
// the chosen way and quic says whether the server offers QUIC. With `ways` from the server there is also
// "offers":{"streams":true,"everything":false}: whether it takes streams, and whether it carries all
// traffic or only the services in its catalog.
// Otherwise returns an error message.
char* rm_profile_check(const char* profile_text, const char* ways, char** summary_json);

// Turns a roommate://import/ link into profile text. Returns NULL and sets *error when the link is
// not valid.
char* rm_import_link_parse(const char* link, char** error);

// Creates a tunnel. Returns NULL and sets *error when the profile is not valid.
rm_tunnel* rm_tunnel_create(const char* profile_text, const rm_options* options, rm_callbacks callbacks, char** error);

// One of the servers the user added.
typedef struct {
  // What the app calls it: letters, digits and "-", at most 64.
  const char* id;
  const char* profile;
  rm_options options;  // ask_seconds is not used here
  // Zero: it is not used now. What is kept about it stays.
  int on;
  // Non-zero: it may carry the sites of a server that is down, when it has them too.
  int takes_over;
} rm_server;

// As in rm_callbacks, about one server. Any of them may be NULL.
typedef struct {
  void (*status)(void* context, const char* server, const char* status_json);
  void (*catalog)(void* context, const char* server, const char* catalog_json);
  void (*ways)(void* context, const char* server, const char* ways);
} rm_server_callbacks;

// Creates a tunnel that uses all servers that are on, at most RM_MOST_SERVERS. Each site goes to the first one in this
// order that has it in its list (src/client/servers/order.hpp). With one server it is the same as rm_tunnel_create.
//
// `lists_folder`: where to keep the lists of the servers between runs, one file each, for the times when a server
// cannot be reached; those of servers that are not named here are deleted. NULL keeps none.
//
// callbacks.status is about all of them: connected as soon as one is; with several, its transport and problem are
// empty. callbacks.catalog and callbacks.ways are not called. All get callbacks.context.
//
// With several, options.routing is not used: a server gives its list, or carries everything.
#define RM_MOST_SERVERS 5
rm_tunnel* rm_tunnel_create_several(const rm_server* servers, size_t count, const char* lists_folder,
                                    rm_callbacks callbacks, rm_server_callbacks server_callbacks, char** error);
// Runs until rm_tunnel_stop, a fatal error, or the server gives up. Returns 0 or an error code.
int rm_tunnel_run(rm_tunnel* tunnel);
void rm_tunnel_stop(rm_tunnel* tunnel);
// Packets from the system (NEPacketTunnelFlow.readPackets).
void rm_tunnel_inbound(rm_tunnel* tunnel, const rm_packet* packets, size_t count);
// Changes the chosen services while connected (listed routing).
void rm_tunnel_select(rm_tunnel* tunnel, const char* const* services, size_t count);
// The same for one server of rm_tunnel_create_several.
void rm_tunnel_select_on(rm_tunnel* tunnel, const char* server, const char* const* services, size_t count);
// A new order of the servers that are on, the first one first, and whether each takes over.
void rm_tunnel_arrange(rm_tunnel* tunnel, const char* const* servers, const int* takes_over, size_t count);
// The system's network changed (NWPathMonitor, or the provider's defaultPath observer).
void rm_tunnel_network_changed(rm_tunnel* tunnel);
// The device woke up (the provider's wake()): the connection may have died meanwhile.
void rm_tunnel_woke(rm_tunnel* tunnel);
// Frees the tunnel. Call after rm_tunnel_run has returned, or instead of it.
void rm_tunnel_free(rm_tunnel* tunnel);

// Words for an error code returned by rm_tunnel_run. Static, do not free.
const char* rm_error_text(int code);
// Non-zero when the code means that the server did not accept the profile's token and secret.
int rm_error_is_login(int code);
void rm_string_free(char* s);

#ifdef __cplusplus
}
#endif
