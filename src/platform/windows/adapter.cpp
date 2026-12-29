#include "platform/windows/adapter.hpp"

#include <winsock2.h>

#include <windows.h>

#include <array>
#include <cstring>
#include <vector>

namespace roommate::platform::win {

using core::Errc;
using core::fail;

namespace {

constexpr const wchar_t* interface_name = L"Roommate";
// The same one each time, so that Windows takes it for the same network.
constexpr GUID interface_id = {0x7a1f3c52, 0x9d0e, 0x4b6a, {0x8e, 0x21, 0x5c, 0x47, 0xb0, 0x93, 0xd6, 0x1e}};
constexpr DWORD ring_bytes = 4u << 20;
// Packets handed on in one go, so that a busy interface does not hold up its own answers.
constexpr std::size_t read_batch = 64;

}

// The functions of wintun.dll, which lies beside this program.
struct TunnelAdapter::Wintun {
  using Adapter = struct AdapterTag*;
  using Session = struct SessionTag*;

  Adapter(WINAPI* create_adapter)(const wchar_t* name, const wchar_t* type, const GUID* id) = nullptr;
  void(WINAPI* close_adapter)(Adapter) = nullptr;
  Session(WINAPI* start_session)(Adapter, DWORD capacity) = nullptr;
  void(WINAPI* end_session)(Session) = nullptr;
  HANDLE(WINAPI* read_event)(Session) = nullptr;
  BYTE*(WINAPI* receive)(Session, DWORD* size) = nullptr;
  void(WINAPI* release)(Session, const BYTE*) = nullptr;
  BYTE*(WINAPI* allocate)(Session, DWORD size) = nullptr;
  void(WINAPI* send)(Session, const BYTE*) = nullptr;

  HMODULE library = nullptr;
  Adapter adapter = nullptr;
  Session session = nullptr;
  HANDLE stop = nullptr;

  Wintun() = default;
  Wintun(const Wintun&) = delete;
  Wintun& operator=(const Wintun&) = delete;
  ~Wintun() {
    if (session != nullptr) {
      end_session(session);
    }
    if (adapter != nullptr) {
      close_adapter(adapter);
    }
    if (stop != nullptr) {
      ::CloseHandle(stop);
    }
    if (library != nullptr) {
      ::FreeLibrary(library);
    }
  }

  bool load() {
    // Only from this program's folder: this process has every right, and other folders may be open to others.
    library =
        ::LoadLibraryExW(L"wintun.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    return library != nullptr && find(create_adapter, "WintunCreateAdapter") &&
           find(close_adapter, "WintunCloseAdapter") && find(start_session, "WintunStartSession") &&
           find(end_session, "WintunEndSession") && find(read_event, "WintunGetReadWaitEvent") &&
           find(receive, "WintunReceivePacket") && find(release, "WintunReleaseReceivePacket") &&
           find(allocate, "WintunAllocateSendPacket") && find(send, "WintunSendPacket");
  }

private:
  template <typename Function>
  bool find(Function& out, const char* name) {
    const auto found = ::GetProcAddress(library, name);
    static_assert(sizeof(out) == sizeof(found));
    std::memcpy(&out, &found, sizeof(out));
    return found != nullptr;
  }
};

TunnelAdapter::TunnelAdapter() = default;

TunnelAdapter::~TunnelAdapter() { stop(); }

core::Status TunnelAdapter::start(unsigned, Inbound inbound) {
  auto w = std::make_unique<Wintun>();
  if (!w->load()) {
    return fail(Errc::unsupported);
  }
  w->adapter = w->create_adapter(interface_name, interface_name, &interface_id);
  if (w->adapter == nullptr) {
    return fail(Errc::tun_open);
  }
  w->session = w->start_session(w->adapter, ring_bytes);
  w->stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (w->session == nullptr || w->stop == nullptr) {
    return fail(Errc::io);
  }
  wintun_ = std::move(w);
  reader_ = std::thread([this, inbound = std::move(inbound)] { read(inbound); });
  return {};
}

void TunnelAdapter::read(const Inbound& inbound) const {
  const auto& w = *wintun_;
  const std::array<HANDLE, 2> events{w.stop, w.read_event(w.session)};
  std::vector<std::span<const std::uint8_t>> batch;
  while (::WaitForSingleObject(w.stop, 0) != WAIT_OBJECT_0) {
    DWORD why = ERROR_SUCCESS;
    while (batch.size() < read_batch) {
      DWORD size = 0;
      const auto* packet = w.receive(w.session, &size);
      if (packet == nullptr) {
        why = ::GetLastError();
        break;
      }
      batch.emplace_back(packet, size);
    }
    if (!batch.empty()) {
      inbound(batch);
      for (const auto& packet : batch) {
        w.release(w.session, packet.data());
      }
      batch.clear();
    }
    if (why == ERROR_NO_MORE_ITEMS) {
      ::WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(), FALSE, INFINITE);
    } else if (why != ERROR_SUCCESS) {
      return;  // the interface is gone
    }
  }
}

void TunnelAdapter::write(Packets packets) {
  if (!wintun_) {
    return;
  }
  for (const auto& packet : packets) {
    // Nothing when the ring is full: then the packet is lost, as on a busy network.
    if (auto* room = wintun_->allocate(wintun_->session, static_cast<DWORD>(packet.size()))) {
      std::memcpy(room, packet.data(), packet.size());
      wintun_->send(wintun_->session, room);
    }
  }
}

void TunnelAdapter::stop() {
  if (wintun_) {
    ::SetEvent(wintun_->stop);
    reader_.join();
    wintun_.reset();
  }
}

std::string TunnelAdapter::name() const { return "Roommate"; }

}
