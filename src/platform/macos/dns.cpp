#include "platform/macos/dns.hpp"

#include <fstream>
#include <iterator>
#include <mutex>

#include <SystemConfiguration/SystemConfiguration.h>
#include <dispatch/dispatch.h>

namespace roommate::platform::mac {

using core::Errc;
using core::fail;

namespace {

template <typename T>
struct Cf {
  T ref = nullptr;
  Cf() = default;
  explicit Cf(T r) : ref(r) {}
  Cf(const Cf&) = delete;
  Cf& operator=(const Cf&) = delete;
  Cf(Cf&& o) noexcept : ref(o.ref) { o.ref = nullptr; }
  Cf& operator=(Cf&& o) noexcept {
    std::swap(ref, o.ref);
    return *this;
  }
  ~Cf() {
    if (ref != nullptr) {
      CFRelease(ref);
    }
  }
  explicit operator bool() const noexcept { return ref != nullptr; }
};

Cf<CFStringRef> str(const std::string& s) {
  return Cf<CFStringRef>(CFStringCreateWithCString(kCFAllocatorDefault, s.c_str(), kCFStringEncodingUTF8));
}

std::string to_std(CFStringRef s) {
  if (s == nullptr) {
    return {};
  }
  char buf[256] = {};
  if (!CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8)) {
    return {};
  }
  return buf;
}

Cf<SCDynamicStoreRef> open_store(const std::string& tag, SCDynamicStoreCallBack cb, void* info) {
  SCDynamicStoreContext ctx{0, info, nullptr, nullptr, nullptr};
  auto name = str(tag);
  return Cf<SCDynamicStoreRef>(SCDynamicStoreCreate(kCFAllocatorDefault, name.ref, cb, info ? &ctx : nullptr));
}

std::vector<std::string> dns_targets(SCDynamicStoreRef store) {
  std::vector<std::string> out;
  Cf<CFStringRef> pattern(SCDynamicStoreKeyCreateNetworkServiceEntity(kCFAllocatorDefault, kSCDynamicStoreDomainState,
                                                                      kSCCompAnyRegex, kSCEntNetIPv4));
  Cf<CFArrayRef> keys(SCDynamicStoreCopyKeyList(store, pattern.ref));
  if (!keys) {
    return out;
  }
  for (CFIndex i = 0; i < CFArrayGetCount(keys.ref); ++i) {
    auto key = static_cast<CFStringRef>(CFArrayGetValueAtIndex(keys.ref, i));
    Cf<CFArrayRef> parts(CFStringCreateArrayBySeparatingStrings(kCFAllocatorDefault, key, CFSTR("/")));
    if (!parts || CFArrayGetCount(parts.ref) < 5) {
      continue;
    }
    auto service = static_cast<CFStringRef>(CFArrayGetValueAtIndex(parts.ref, 3));
    for (auto domain : {kSCDynamicStoreDomainState, kSCDynamicStoreDomainSetup}) {
      Cf<CFStringRef> k(
          SCDynamicStoreKeyCreateNetworkServiceEntity(kCFAllocatorDefault, domain, service, kSCEntNetDNS));
      if (domain == kSCDynamicStoreDomainSetup) {
        Cf<CFPropertyListRef> v(SCDynamicStoreCopyValue(store, k.ref));
        if (!v || CFGetTypeID(v.ref) != CFDictionaryGetTypeID() ||
            !CFDictionaryContainsKey(static_cast<CFDictionaryRef>(v.ref), kSCPropNetDNSServerAddresses)) {
          continue;
        }
      }
      out.push_back(to_std(k.ref));
    }
  }
  return out;
}

bool same_servers(CFPropertyListRef v, CFArrayRef servers) {
  if (v == nullptr || CFGetTypeID(v) != CFDictionaryGetTypeID()) {
    return false;
  }
  auto cur = CFDictionaryGetValue(static_cast<CFDictionaryRef>(v), kSCPropNetDNSServerAddresses);
  return cur != nullptr && CFEqual(cur, servers);
}

std::vector<core::Ipv4> servers_in(CFPropertyListRef v) {
  std::vector<core::Ipv4> out;
  if (v == nullptr || CFGetTypeID(v) != CFDictionaryGetTypeID()) {
    return out;
  }
  auto arr = CFDictionaryGetValue(static_cast<CFDictionaryRef>(v), kSCPropNetDNSServerAddresses);
  if (arr == nullptr || CFGetTypeID(arr) != CFArrayGetTypeID()) {
    return out;
  }
  for (CFIndex i = 0; i < CFArrayGetCount(static_cast<CFArrayRef>(arr)); ++i) {
    auto s = static_cast<CFStringRef>(CFArrayGetValueAtIndex(static_cast<CFArrayRef>(arr), i));
    if (auto ip = core::Ipv4::parse(to_std(s))) {
      out.push_back(*ip);
    }
  }
  return out;
}

// The DNS keys of the network service in use: the operator's setting, then the network's.
std::vector<Cf<CFStringRef>> primary_dns_keys(SCDynamicStoreRef store) {
  std::vector<Cf<CFStringRef>> out;
  Cf<CFStringRef> key(
      SCDynamicStoreKeyCreateNetworkGlobalEntity(kCFAllocatorDefault, kSCDynamicStoreDomainState, kSCEntNetIPv4));
  Cf<CFPropertyListRef> v(SCDynamicStoreCopyValue(store, key.ref));
  if (!v || CFGetTypeID(v.ref) != CFDictionaryGetTypeID()) {
    return out;
  }
  auto service = CFDictionaryGetValue(static_cast<CFDictionaryRef>(v.ref), kSCDynamicStorePropNetPrimaryService);
  if (service == nullptr || CFGetTypeID(service) != CFStringGetTypeID()) {
    return out;
  }
  for (auto domain : {kSCDynamicStoreDomainSetup, kSCDynamicStoreDomainState}) {
    out.emplace_back(SCDynamicStoreKeyCreateNetworkServiceEntity(kCFAllocatorDefault, domain,
                                                                 static_cast<CFStringRef>(service), kSCEntNetDNS));
  }
  return out;
}

void restore_map(SCDynamicStoreRef store, CFDictionaryRef originals) {
  const CFIndex n = CFDictionaryGetCount(originals);
  std::vector<const void*> keys(static_cast<std::size_t>(n));
  std::vector<const void*> values(static_cast<std::size_t>(n));
  CFDictionaryGetKeysAndValues(originals, keys.data(), values.data());
  for (CFIndex i = 0; i < n; ++i) {
    auto key = static_cast<CFStringRef>(keys[static_cast<std::size_t>(i)]);
    auto value = static_cast<CFDictionaryRef>(values[static_cast<std::size_t>(i)]);
    if (CFDictionaryGetCount(value) == 0) {
      SCDynamicStoreRemoveValue(store, key);
    } else {
      SCDynamicStoreSetValue(store, key, value);
    }
  }
}

}

struct DnsOverride::Impl {
  std::string tag;
  std::filesystem::path backup;
  std::mutex mu;
  Cf<SCDynamicStoreRef> store;
  Cf<CFMutableDictionaryRef> originals;
  Cf<CFArrayRef> servers;
  dispatch_queue_t queue = nullptr;
  bool active = false;

  void save() {
    Cf<CFDataRef> data(CFPropertyListCreateData(kCFAllocatorDefault, originals.ref, kCFPropertyListBinaryFormat_v1_0,
                                                0, nullptr));
    if (!data) {
      return;
    }
    std::ofstream f(backup, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(CFDataGetBytePtr(data.ref)), CFDataGetLength(data.ref));
  }

  void override_key(CFStringRef key) {
    Cf<CFPropertyListRef> cur(SCDynamicStoreCopyValue(store.ref, key));
    if (same_servers(cur.ref, servers.ref)) {
      return;
    }
    if (cur && CFGetTypeID(cur.ref) == CFDictionaryGetTypeID()) {
      CFDictionarySetValue(originals.ref, key, cur.ref);
    } else if (!CFDictionaryContainsKey(originals.ref, key)) {
      Cf<CFDictionaryRef> empty(CFDictionaryCreate(kCFAllocatorDefault, nullptr, nullptr, 0,
                                                   &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
      CFDictionarySetValue(originals.ref, key, empty.ref);
    }
    Cf<CFMutableDictionaryRef> next(
        cur && CFGetTypeID(cur.ref) == CFDictionaryGetTypeID()
            ? CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, static_cast<CFDictionaryRef>(cur.ref))
            : CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks));
    CFDictionarySetValue(next.ref, kSCPropNetDNSServerAddresses, servers.ref);
    SCDynamicStoreSetValue(store.ref, key, next.ref);
  }

  void apply_all() {
    for (const auto& k : dns_targets(store.ref)) {
      auto key = str(k);
      override_key(key.ref);
    }
    save();
  }

  static void changed(SCDynamicStoreRef, CFArrayRef, void* info) {
    auto* self = static_cast<Impl*>(info);
    std::lock_guard lock(self->mu);
    if (self->active) {
      self->apply_all();
    }
  }
};

DnsOverride::DnsOverride(std::string tag, std::filesystem::path backup) : impl_(std::make_unique<Impl>()) {
  impl_->tag = std::move(tag);
  impl_->backup = std::move(backup);
}

DnsOverride::~DnsOverride() { revert(); }

core::Status DnsOverride::apply(const std::vector<core::Ipv4>& servers) {
  std::lock_guard lock(impl_->mu);
  if (!impl_->store) {
    impl_->store = open_store(impl_->tag, &Impl::changed, impl_.get());
    if (!impl_->store) {
      return fail(Errc::io);
    }
  }
  std::vector<CFStringRef> raw;
  std::vector<Cf<CFStringRef>> held;
  for (auto s : servers) {
    held.push_back(str(s.str()));
    raw.push_back(held.back().ref);
  }
  impl_->servers = Cf<CFArrayRef>(CFArrayCreate(kCFAllocatorDefault, reinterpret_cast<const void**>(raw.data()),
                                                static_cast<CFIndex>(raw.size()), &kCFTypeArrayCallBacks));
  if (!impl_->originals) {
    impl_->originals = Cf<CFMutableDictionaryRef>(CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
  }
  impl_->active = true;
  impl_->apply_all();
  if (impl_->queue == nullptr) {
    Cf<CFStringRef> svc(SCDynamicStoreKeyCreateNetworkServiceEntity(kCFAllocatorDefault, kSCDynamicStoreDomainState,
                                                                    kSCCompAnyRegex, kSCEntNetIPv4));
    Cf<CFStringRef> dns_state(SCDynamicStoreKeyCreateNetworkServiceEntity(
        kCFAllocatorDefault, kSCDynamicStoreDomainState, kSCCompAnyRegex, kSCEntNetDNS));
    Cf<CFStringRef> dns_setup(SCDynamicStoreKeyCreateNetworkServiceEntity(
        kCFAllocatorDefault, kSCDynamicStoreDomainSetup, kSCCompAnyRegex, kSCEntNetDNS));
    const void* patterns[] = {svc.ref, dns_state.ref, dns_setup.ref};
    Cf<CFArrayRef> list(CFArrayCreate(kCFAllocatorDefault, patterns, 3, &kCFTypeArrayCallBacks));
    SCDynamicStoreSetNotificationKeys(impl_->store.ref, nullptr, list.ref);
    impl_->queue = dispatch_queue_create(nullptr, DISPATCH_QUEUE_SERIAL);
    SCDynamicStoreSetDispatchQueue(impl_->store.ref, impl_->queue);
  }
  return {};
}

void DnsOverride::revert() {
  if (!impl_) {
    return;
  }
  dispatch_queue_t queue = nullptr;
  {
    std::lock_guard lock(impl_->mu);
    impl_->active = false;
    if (impl_->store && impl_->queue != nullptr) {
      SCDynamicStoreSetDispatchQueue(impl_->store.ref, nullptr);
      queue = impl_->queue;
      impl_->queue = nullptr;
    }
  }
  if (queue != nullptr) {
    dispatch_sync(queue, ^{
                  });
    dispatch_release(queue);
  }
  std::lock_guard lock(impl_->mu);
  if (impl_->store && impl_->originals) {
    restore_map(impl_->store.ref, impl_->originals.ref);
    CFDictionaryRemoveAllValues(impl_->originals.ref);
  }
  std::error_code ec;
  std::filesystem::remove(impl_->backup, ec);
}

std::vector<core::Ipv4> DnsOverride::system_servers(const std::string& tag) {
  auto store = open_store(tag, nullptr, nullptr);
  if (!store) {
    return {};
  }
  for (const auto& key : primary_dns_keys(store.ref)) {
    Cf<CFPropertyListRef> v(SCDynamicStoreCopyValue(store.ref, key.ref));
    if (auto out = servers_in(v.ref); !out.empty()) {
      return out;
    }
  }
  return {};
}

std::vector<core::Ipv4> DnsOverride::original_servers() const {
  std::lock_guard lock(impl_->mu);
  if (!impl_->store || !impl_->originals) {
    return {};
  }
  for (const auto& key : primary_dns_keys(impl_->store.ref)) {
    // A network that has just changed may not be overridden yet: then the key still holds its own servers.
    Cf<CFPropertyListRef> now(SCDynamicStoreCopyValue(impl_->store.ref, key.ref));
    const bool ours = same_servers(now.ref, impl_->servers.ref);
    if (auto out = servers_in(ours ? CFDictionaryGetValue(impl_->originals.ref, key.ref) : now.ref); !out.empty()) {
      return out;
    }
  }
  return {};
}

void DnsOverride::restore(const std::string& tag, const std::filesystem::path& backup) {
  std::ifstream f(backup, std::ios::binary);
  if (!f) {
    return;
  }
  std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  Cf<CFDataRef> data(CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(bytes.data()),
                                  static_cast<CFIndex>(bytes.size())));
  Cf<CFPropertyListRef> plist(
      CFPropertyListCreateWithData(kCFAllocatorDefault, data.ref, kCFPropertyListImmutable, nullptr, nullptr));
  auto store = open_store(tag, nullptr, nullptr);
  if (store && plist && CFGetTypeID(plist.ref) == CFDictionaryGetTypeID()) {
    restore_map(store.ref, static_cast<CFDictionaryRef>(plist.ref));
  }
  std::error_code ec;
  std::filesystem::remove(backup, ec);
}

}
