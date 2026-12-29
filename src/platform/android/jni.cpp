// The client for the Android app: the C interface (platform/app/tunnel.h) as functions of the Kotlin object
// org.roommate.app.Native, and the packets between the client and the interface that VpnService made.
//
// Text goes both ways as UTF-8 bytes: Java's own strings have another encoding, and NewStringUTF ends the app at
// what does not fit it, such as an emoji in the name of a service.

#include <fcntl.h>
#include <jni.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "platform/app/tunnel.h"

namespace {

constexpr std::size_t batch_packets = 32;
constexpr std::size_t largest_packet = 9216;

// ---- Text

std::string text_of(JNIEnv* env, jbyteArray bytes) {
  if (bytes == nullptr) {
    return {};
  }
  std::string out(static_cast<std::size_t>(env->GetArrayLength(bytes)), '\0');
  env->GetByteArrayRegion(bytes, 0, static_cast<jsize>(out.size()), reinterpret_cast<jbyte*>(out.data()));
  return out;
}

jbyteArray bytes_of(JNIEnv* env, std::string_view text) {
  const auto size = static_cast<jsize>(text.size());
  const auto out = env->NewByteArray(size);
  if (out != nullptr) {
    env->SetByteArrayRegion(out, 0, size, reinterpret_cast<const jbyte*>(text.data()));
  }
  return out;
}

// Takes a string the client returned.
jbyteArray take(JNIEnv* env, char* text) {
  if (text == nullptr) {
    return nullptr;
  }
  const auto out = bytes_of(env, text);
  rm_string_free(text);
  return out;
}

// {error, result}: one of them is null.
jobjectArray answer(JNIEnv* env, char* error, char* result) {
  const auto out = env->NewObjectArray(2, env->FindClass("[B"), nullptr);
  if (out != nullptr) {
    env->SetObjectArrayElement(out, 0, take(env, error));
    env->SetObjectArrayElement(out, 1, take(env, result));
  }
  return out;
}

class Texts {
public:
  Texts(JNIEnv* env, jobjectArray list) {
    const auto n = list != nullptr ? env->GetArrayLength(list) : 0;
    for (jsize i = 0; i < n; ++i) {
      const auto item = static_cast<jbyteArray>(env->GetObjectArrayElement(list, i));
      texts_.push_back(text_of(env, item));
      env->DeleteLocalRef(item);
    }
    for (const auto& t : texts_) {
      pointers_.push_back(t.c_str());
    }
  }
  Texts(const Texts&) = delete;
  const char* const* data() const { return pointers_.data(); }
  std::size_t size() const { return pointers_.size(); }

private:
  std::vector<std::string> texts_;
  std::vector<const char*> pointers_;
};

// ---- Packets

// The network interface that VpnService made. A change of its routes makes a new one, so the descriptor can be
// replaced while packets flow.
class Interface {
public:
  explicit Interface(rm_tunnel* const& tunnel) : tunnel_(tunnel), wake_(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}
  Interface(const Interface&) = delete;
  ~Interface() {
    {
      const std::lock_guard lock(mu_);
      ending_ = true;
    }
    wake();
    if (reader_.joinable()) {
      reader_.join();
    }
    if (next_ >= 0) {
      ::close(next_);
    }
    ::close(wake_);
  }

  // Takes the descriptor. On the client's thread, like write().
  void use(int fd) {
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    {
      const std::lock_guard lock(mu_);
      if (next_ >= 0) {
        ::close(next_);  // replaced before the reader took it
      }
      next_ = fd;
    }
    out_ = fd;
    wake();
    if (!reader_.joinable()) {
      reader_ = std::thread([this] { read_all(); });
    }
  }

  void write(const rm_packet* packets, std::size_t count) const {
    for (std::size_t i = 0; i < count && out_ >= 0; ++i) {
      // A packet that does not fit now is lost, as on any network.
      while (::write(out_, packets[i].data, packets[i].length) < 0 && errno == EINTR) {
      }
    }
  }

private:
  void wake() const {
    const std::uint64_t one = 1;
    [[maybe_unused]] const auto n = ::write(wake_, &one, sizeof(one));
  }

  void read_all() {
    std::vector<std::uint8_t> buffer(batch_packets * largest_packet);
    int fd = -1;
    for (;;) {
      pollfd wait[2] = {{.fd = wake_, .events = POLLIN, .revents = 0}, {.fd = fd, .events = POLLIN, .revents = 0}};
      if (::poll(wait, 2, -1) < 0 && errno != EINTR) {
        break;
      }
      if (wait[0].revents != 0) {
        std::uint64_t count = 0;
        [[maybe_unused]] const auto n = ::read(wake_, &count, sizeof(count));
        const std::lock_guard lock(mu_);
        if (ending_) {
          break;
        }
        if (next_ >= 0) {
          if (fd >= 0) {
            ::close(fd);
          }
          fd = std::exchange(next_, -1);
          continue;
        }
      }
      if (wait[1].revents != 0 && !read_batch(fd, buffer)) {
        // The system took the interface away: another one may come. It stays open, because the client's thread may
        // still write to it.
        pollfd only_wake = wait[0];
        ::poll(&only_wake, 1, -1);
      }
    }
    if (fd >= 0) {
      ::close(fd);
    }
  }

  // False when the interface is gone.
  bool read_batch(int fd, std::vector<std::uint8_t>& buffer) {
    rm_packet packets[batch_packets];
    std::size_t count = 0;
    bool alive = true;
    while (count < batch_packets) {
      auto* at = buffer.data() + count * largest_packet;
      const auto n = ::read(fd, at, largest_packet);
      if (n > 0) {
        packets[count++] = {.data = at, .length = static_cast<std::size_t>(n)};
      } else if (n == 0 || errno != EINTR) {
        alive = n < 0 && errno == EAGAIN;
        break;
      }
    }
    if (count > 0) {
      rm_tunnel_inbound(tunnel_, packets, count);
    }
    return alive;
  }

  rm_tunnel* const& tunnel_;
  const int wake_;
  int out_ = -1;  // the client's thread only
  std::mutex mu_;
  int next_ = -1;
  bool ending_ = false;
  std::thread reader_;
};

// ---- A tunnel and who listens to it

struct Methods {
  jmethodID apply_network, status, catalog, ways, server_status, server_catalog, server_ways, log, system_dns;
};
Methods methods;

struct Session {
  rm_tunnel* tunnel = nullptr;
  jobject listener = nullptr;
  JNIEnv* env = nullptr;  // of the thread in run(), where every callback comes
  std::unique_ptr<Interface> interface;
};

Session& session(void* context) { return *static_cast<Session*>(context); }
Session& session(jlong handle) { return *reinterpret_cast<Session*>(handle); }

// An exception in Kotlin must not reach the next call into Java, which would end the app.
bool threw(JNIEnv* env) {
  if (!env->ExceptionCheck()) {
    return false;
  }
  env->ExceptionDescribe();
  env->ExceptionClear();
  return true;
}

void tell(void* context, jmethodID method, const char* text) {
  auto& s = session(context);
  const auto bytes = bytes_of(s.env, text);
  s.env->CallVoidMethod(s.listener, method, bytes);
  threw(s.env);
  s.env->DeleteLocalRef(bytes);
}

void tell(void* context, jmethodID method, const char* server, const char* text) {
  auto& s = session(context);
  const auto id = bytes_of(s.env, server);
  const auto bytes = bytes_of(s.env, text);
  s.env->CallVoidMethod(s.listener, method, id, bytes);
  threw(s.env);
  s.env->DeleteLocalRef(bytes);
  s.env->DeleteLocalRef(id);
}

rm_callbacks callbacks_for(Session& s) {
  rm_callbacks cb{};
  cb.context = &s;
  cb.write_packets = [](void* c, const rm_packet* packets, size_t count) {
    session(c).interface->write(packets, count);
  };
  cb.apply_network = [](void* c, const char* json) {
    auto& me = session(c);
    const auto bytes = bytes_of(me.env, json);
    const int fd = me.env->CallIntMethod(me.listener, methods.apply_network, bytes);
    const bool failed = threw(me.env);
    me.env->DeleteLocalRef(bytes);
    if (failed || fd < 0) {
      return 1;
    }
    me.interface->use(fd);
    return 0;
  };
  cb.status = [](void* c, const char* json) { tell(c, methods.status, json); };
  cb.catalog = [](void* c, const char* json) { tell(c, methods.catalog, json); };
  cb.ways = [](void* c, const char* text) { tell(c, methods.ways, text); };
  cb.log = [](void* c, int level, const char* line) {
    auto& me = session(c);
    const auto bytes = bytes_of(me.env, line);
    me.env->CallVoidMethod(me.listener, methods.log, level, bytes);
    threw(me.env);
    me.env->DeleteLocalRef(bytes);
  };
  cb.system_dns = [](void* c, uint32_t* addresses, size_t capacity) -> size_t {
    auto& me = session(c);
    const auto found = static_cast<jintArray>(me.env->CallObjectMethod(me.listener, methods.system_dns));
    if (threw(me.env) || found == nullptr) {
      return 0;
    }
    const auto n = std::min(static_cast<size_t>(me.env->GetArrayLength(found)), capacity);
    me.env->GetIntArrayRegion(found, 0, static_cast<jsize>(n), reinterpret_cast<jint*>(addresses));
    me.env->DeleteLocalRef(found);
    return n;
  };
  return cb;
}

// ---- What Kotlin calls

// The options in the order of Native.create; they point into this.
class Options {
public:
  Options(JNIEnv* env, jint routing, jint path, jboolean quic, jbyteArray way, jbyteArray ways, jobjectArray services)
      : way_(text_of(env, way)), ways_(text_of(env, ways)), services_(env, services) {
    c.routing = static_cast<rm_routing>(routing);
    c.path = static_cast<rm_path>(path);
    c.no_quic = quic ? 0 : 1;
    c.way = way_.c_str();
    c.ways = ways_.c_str();
    c.has_services = services != nullptr ? 1 : 0;
    c.services = services_.data();
    c.service_count = services_.size();
  }
  Options(const Options&) = delete;

  rm_options c{};

private:
  std::string way_;
  std::string ways_;
  Texts services_;
};

// Finishes the session, or throws what is wrong.
jlong started(JNIEnv* env, std::unique_ptr<Session> s, char* error, jobject listener) {
  if (s->tunnel == nullptr) {
    // Our own words, in plain ASCII.
    env->ThrowNew(env->FindClass("java/lang/IllegalArgumentException"),
                  error != nullptr ? error : "The profile is not valid.");
    rm_string_free(error);
    return 0;
  }
  s->listener = env->NewGlobalRef(listener);
  return reinterpret_cast<jlong>(s.release());
}

jobjectArray check_profile(JNIEnv* env, jobject, jbyteArray profile, jbyteArray ways) {
  const auto known = text_of(env, ways);
  char* summary = nullptr;
  char* error = rm_profile_check(text_of(env, profile).c_str(), ways != nullptr ? known.c_str() : nullptr, &summary);
  return answer(env, error, summary);
}

jobjectArray profile_from_link(JNIEnv* env, jobject, jbyteArray link) {
  char* error = nullptr;
  char* text = rm_import_link_parse(text_of(env, link).c_str(), &error);
  return answer(env, error, text);
}

jlong create_tunnel(JNIEnv* env, jobject, jbyteArray profile, jint routing, jint path, jboolean quic, jbyteArray way,
                    jbyteArray ways, jobjectArray services, jint ask_seconds, jobject listener) {
  Options options(env, routing, path, quic, way, ways, services);
  options.c.ask_seconds = static_cast<unsigned>(ask_seconds);

  auto s = std::make_unique<Session>();
  s->interface = std::make_unique<Interface>(s->tunnel);
  char* error = nullptr;
  s->tunnel = rm_tunnel_create(text_of(env, profile).c_str(), &options.c, callbacks_for(*s), &error);
  return started(env, std::move(s), error, listener);
}

// `servers`: objects of Native.Server.
jlong create_several(JNIEnv* env, jobject, jobjectArray servers, jbyteArray folder, jobject listener) {
  const auto count = env->GetArrayLength(servers);
  std::vector<std::string> ids;
  std::vector<std::string> profiles;
  std::vector<std::unique_ptr<Options>> options;
  std::vector<rm_server> list;
  const auto type = env->FindClass("org/roommate/app/Native$Server");
  const auto field = [&](const char* name, const char* signature) { return env->GetFieldID(type, name, signature); };
  for (jsize i = 0; i < count; ++i) {
    const auto it = env->GetObjectArrayElement(servers, i);
    const auto bytes = [&](const char* name) {
      return static_cast<jbyteArray>(env->GetObjectField(it, field(name, "[B")));
    };
    ids.push_back(text_of(env, bytes("id")));
    profiles.push_back(text_of(env, bytes("profile")));
    options.push_back(std::make_unique<Options>(
        env, env->GetIntField(it, field("routing", "I")), env->GetIntField(it, field("path", "I")),
        env->GetBooleanField(it, field("quic", "Z")), bytes("way"), bytes("ways"),
        static_cast<jobjectArray>(env->GetObjectField(it, field("services", "[[B")))));
    list.push_back({.id = nullptr,
                    .profile = nullptr,
                    .options = options.back()->c,
                    .on = env->GetBooleanField(it, field("on", "Z")),
                    .takes_over = env->GetBooleanField(it, field("takesOver", "Z"))});
    env->DeleteLocalRef(it);
  }
  for (std::size_t i = 0; i < list.size(); ++i) {
    list[i].id = ids[i].c_str();
    list[i].profile = profiles[i].c_str();
  }
  rm_server_callbacks cb{};
  cb.status = [](void* c, const char* server, const char* json) { tell(c, methods.server_status, server, json); };
  cb.catalog = [](void* c, const char* server, const char* json) { tell(c, methods.server_catalog, server, json); };
  cb.ways = [](void* c, const char* server, const char* text) { tell(c, methods.server_ways, server, text); };

  auto s = std::make_unique<Session>();
  s->interface = std::make_unique<Interface>(s->tunnel);
  char* error = nullptr;
  s->tunnel =
      rm_tunnel_create_several(list.data(), list.size(), text_of(env, folder).c_str(), callbacks_for(*s), cb, &error);
  return started(env, std::move(s), error, listener);
}

jint run_tunnel(JNIEnv* env, jobject, jlong handle) {
  auto& s = session(handle);
  s.env = env;
  return rm_tunnel_run(s.tunnel);
}

void stop_tunnel(JNIEnv*, jobject, jlong handle) { rm_tunnel_stop(session(handle).tunnel); }

void select_services(JNIEnv* env, jobject, jlong handle, jbyteArray server, jobjectArray services) {
  const Texts chosen(env, services);
  rm_tunnel_select_on(session(handle).tunnel, text_of(env, server).c_str(), chosen.data(), chosen.size());
}

void arrange(JNIEnv* env, jobject, jlong handle, jobjectArray servers, jbooleanArray takes_over) {
  const Texts order(env, servers);
  std::vector<jboolean> over(order.size());
  env->GetBooleanArrayRegion(takes_over, 0, static_cast<jsize>(over.size()), over.data());
  const std::vector<int> flags(over.begin(), over.end());
  rm_tunnel_arrange(session(handle).tunnel, order.data(), flags.data(), order.size());
}

void network_changed(JNIEnv*, jobject, jlong handle) { rm_tunnel_network_changed(session(handle).tunnel); }

void woke(JNIEnv*, jobject, jlong handle) { rm_tunnel_woke(session(handle).tunnel); }

void free_tunnel(JNIEnv* env, jobject, jlong handle) {
  const std::unique_ptr<Session> s(&session(handle));
  s->interface.reset();  // its thread uses the tunnel
  rm_tunnel_free(s->tunnel);
  env->DeleteGlobalRef(s->listener);
}

jbyteArray error_text(JNIEnv* env, jobject, jint code) { return bytes_of(env, rm_error_text(code)); }

jboolean is_login_error(JNIEnv*, jobject, jint code) { return rm_error_is_login(code) != 0 ? JNI_TRUE : JNI_FALSE; }

template <typename F>
JNINativeMethod method(const char* name, const char* signature, F* function) {
  return {name, signature, reinterpret_cast<void*>(function)};
}

}

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
  JNIEnv* env = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
    return JNI_ERR;
  }
  const auto native = env->FindClass("org/roommate/app/Native");
  const auto listener = env->FindClass("org/roommate/app/Native$Listener");
  if (native == nullptr || listener == nullptr) {
    return JNI_ERR;
  }
  // Where Android keeps the certificates it trusts: updated with the system since Android 14, and before that. A
  // server without a pinned certificate is checked against them.
  ::setenv("SSL_CERT_DIR", "/apex/com.android.conscrypt/cacerts:/system/etc/security/cacerts", 1);
  methods = {.apply_network = env->GetMethodID(listener, "applyNetwork", "([B)I"),
             .status = env->GetMethodID(listener, "status", "([B)V"),
             .catalog = env->GetMethodID(listener, "catalog", "([B)V"),
             .ways = env->GetMethodID(listener, "ways", "([B)V"),
             .server_status = env->GetMethodID(listener, "serverStatus", "([B[B)V"),
             .server_catalog = env->GetMethodID(listener, "serverCatalog", "([B[B)V"),
             .server_ways = env->GetMethodID(listener, "serverWays", "([B[B)V"),
             .log = env->GetMethodID(listener, "log", "(I[B)V"),
             .system_dns = env->GetMethodID(listener, "systemDns", "()[I")};
  const JNINativeMethod functions[] = {
      method("check", "([B[B)[[B", check_profile),
      method("profileFromLink", "([B)[[B", profile_from_link),
      method("create", "([BIIZ[B[B[[BILorg/roommate/app/Native$Listener;)J", create_tunnel),
      method("createSeveral", "([Lorg/roommate/app/Native$Server;[BLorg/roommate/app/Native$Listener;)J",
             create_several),
      method("run", "(J)I", run_tunnel),
      method("stop", "(J)V", stop_tunnel),
      method("select", "(J[B[[B)V", select_services),
      method("arrange", "(J[[B[Z)V", arrange),
      method("networkChanged", "(J)V", network_changed),
      method("woke", "(J)V", woke),
      method("free", "(J)V", free_tunnel),
      method("errorText", "(I)[B", error_text),
      method("isLoginError", "(I)Z", is_login_error),
  };
  if (env->ExceptionCheck() || env->RegisterNatives(native, functions, std::size(functions)) != JNI_OK) {
    return JNI_ERR;
  }
  // A connection the server drops must not end the app.
  std::signal(SIGPIPE, SIG_IGN);
  return JNI_VERSION_1_6;
}
