#pragma once

// A C interface to the server manager (manager.hpp), for the app (Swift) and later the Linux app.
// Nothing here is a stable public API.
//
// The app sends requests as JSON and shows what comes back; it decides nothing itself. Requests:
//   {"id":7,"do":"servers.add","name":"Frankfurt","host":"203.0.113.5","port":22,"user":"root",
//    "key":{"kind":"device"}}          or
//    "key":{"kind":"file","text":"-----BEGIN…","passphrase":"…","label":"id_ed25519"}
//   -> {"pending":"…","fingerprint":"SHA256:…"}; then "servers.trust" or "servers.cancel" with "pending".
// Quick, answered by rm_manager_query: servers.list, device_key.line {"limited":bool},
//   user_name.check {"name"}, device.suggested_name.
// In the background, answered by an event with the same id (rm_manager_send):
//   servers.add, servers.trust, servers.cancel, servers.update {"server","name","label","address"},
//   servers.remove, servers.move {"server","to"}, servers.refresh {"server"} (none: all),
//   servers.selftest, servers.recheck_sudo, servers.restart,
//   users.add {"servers":[…],"name"}, users.pause, users.resume, users.remove, users.link
//   {"server","name"}, device.connect {"server","name"},
//   settings.list, settings.set {"server","setting","value"} or {"server","changes":{…}} (several at once),
//   settings.unset {"server","setting"}, settings.certificate {"server","value"} (certificate and key, PEM;
//   websocket.certificate = files uses it), catalog.list, catalog.refresh,
//   catalog.add {"server","name","value"} (value: sites, IPv4 ranges and network numbers, as typed),
//   access.list, access.remove {"server","fingerprint"}.
// Events: {"id":7,"result":{…}} or {"id":7,"error":{"kind":"…","key":"…","message":"…"}};
//   {"event":"servers","servers":[…]} whenever a server or its state changes.
//
// Threads: callbacks run on the manager's threads. Strings passed in are UTF-8 and copied; strings
// returned are freed with rm_manager_string_free.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rm_manager rm_manager;

typedef struct {
  void* context;
  void (*event)(void* context, const char* json);
  // The device key's public point, 65 bytes (0x04, x, y); made on first use. 0 on success.
  int (*device_key_public)(void* context, uint8_t out[65]);
  // Signs data (ECDSA P-256, SHA-256) with the device key; the DER signature into der (up to
  // *der_len bytes), its length into *der_len. 0 on success, non-zero when refused.
  int (*device_key_sign)(void* context, const uint8_t* data, size_t len, uint8_t* der, size_t* der_len);
  // Secrets kept on this device (the Keychain). get: 0 and the length in *len when found and it fits
  // (call with data NULL to learn the length); non-zero when there is none.
  int (*secret_put)(void* context, const char* name, const uint8_t* data, size_t len);
  int (*secret_get)(void* context, const char* name, uint8_t* data, size_t* len);
  void (*secret_delete)(void* context, const char* name);
} rm_manager_host;

// data_dir: a folder the manager keeps its list of servers in. NULL and *error on failure.
rm_manager* rm_manager_create(const char* data_dir, const char* device_name, rm_manager_host host, char** error);
char* rm_manager_query(rm_manager* m, const char* request_json);
void rm_manager_send(rm_manager* m, const char* request_json);
// Waits for running requests to end, then frees.
void rm_manager_free(rm_manager* m);
void rm_manager_string_free(char* s);

#ifdef __cplusplus
}
#endif
