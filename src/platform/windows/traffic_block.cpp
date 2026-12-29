#include "platform/windows/traffic_block.hpp"

#include <winsock2.h>

#include <windows.h>

#include <fwpmu.h>
#include <rpc.h>

#include <array>
#include <initializer_list>
#include <string>
#include <vector>

namespace roommate::platform::win {

using core::Errc;
using core::fail;

namespace {

// From Windows' fwpmu.h; the headers of other compilers leave them out.
constexpr GUID connect_v4 = {0xc38d57d1, 0x05a7, 0x4c33, {0x90, 0x4f, 0x7f, 0xbc, 0xee, 0xe6, 0x0e, 0x82}};
constexpr GUID connect_v6 = {0x4a72393b, 0x319f, 0x44bc, {0x84, 0xc3, 0xba, 0x54, 0xdc, 0xb3, 0xb6, 0xb4}};
constexpr GUID remote_port = {0xc35a604d, 0xd22b, 0x4e1a, {0x91, 0xb4, 0x68, 0xf6, 0x74, 0xee, 0x67, 0x4b}};
constexpr GUID remote_address = {0xb235ae9a, 0x1d64, 0x49b8, {0xa4, 0x4c, 0x5f, 0xf3, 0xd9, 0x09, 0x50, 0x45}};
constexpr GUID local_interface = {0x4cd62a49, 0x59c3, 0x4969, {0xb7, 0xf3, 0xbd, 0xa5, 0xd3, 0x28, 0x90, 0xa4}};
constexpr GUID program = {0xd78e1e87, 0x8644, 0x4ea5, {0x94, 0x37, 0xd8, 0x09, 0xec, 0xef, 0xc9, 0x71}};
constexpr GUID flags = {0x632ce23b, 0x5167, 0x435c, {0x86, 0xd7, 0xe9, 0x03, 0x68, 0x4a, 0xa8, 0x0c}};

constexpr UINT32 dynamic_session = 1;  // FWPM_SESSION_FLAG_DYNAMIC
constexpr UINT8 permit_weight = 15;
constexpr UINT8 block_weight = 1;

using Conditions = std::vector<FWPM_FILTER_CONDITION0>;

FWPM_FILTER_CONDITION0 condition(const GUID& field) {
  FWPM_FILTER_CONDITION0 c{};
  c.fieldKey = field;
  c.matchType = FWP_MATCH_EQUAL;
  return c;
}

FWPM_FILTER_CONDITION0 to_port(UINT16 port) {
  auto c = condition(remote_port);
  c.conditionValue.type = FWP_UINT16;
  c.conditionValue.uint16 = port;
  return c;
}

FWPM_FILTER_CONDITION0 to_loopback() {
  auto c = condition(flags);
  c.matchType = FWP_MATCH_FLAGS_ALL_SET;
  c.conditionValue.type = FWP_UINT32;
  c.conditionValue.uint32 = FWP_CONDITION_FLAG_IS_LOOPBACK;
  return c;
}

FWPM_FILTER_CONDITION0 through(UINT64& luid) {
  auto c = condition(local_interface);
  c.conditionValue.type = FWP_UINT64;
  c.conditionValue.uint64 = &luid;
  return c;
}

FWPM_FILTER_CONDITION0 to_network(FWP_V6_ADDR_AND_MASK& network) {
  auto c = condition(remote_address);
  c.conditionValue.type = FWP_V6_ADDR_MASK;
  c.conditionValue.v6AddrMask = &network;
  return c;
}

class Filters {
public:
  Filters(HANDLE engine, const GUID& layer_of_ours) : engine_(engine), sublayer_(layer_of_ours) {}

  void add(const GUID& layer, bool permit, Conditions conditions) {
    std::wstring name = L"Roommate";
    FWPM_FILTER0 f{};
    f.displayData.name = name.data();
    f.layerKey = layer;
    f.subLayerKey = sublayer_;
    f.weight.type = FWP_UINT8;
    f.weight.uint8 = permit ? permit_weight : block_weight;
    f.action.type = permit ? FWP_ACTION_PERMIT : FWP_ACTION_BLOCK;
    f.numFilterConditions = static_cast<UINT32>(conditions.size());
    f.filterCondition = conditions.data();
    ok_ = ok_ && ::FwpmFilterAdd0(engine_, &f, nullptr, nullptr) == ERROR_SUCCESS;
  }
  bool ok() const { return ok_; }

private:
  HANDLE engine_;
  GUID sublayer_;
  bool ok_ = true;
};

bool permit_own_program(Filters& filters) {
  std::wstring path(32768, L'\0');
  path.resize(::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
  FWP_BYTE_BLOB* id = nullptr;
  if (path.empty() || ::FwpmGetAppIdFromFileName0(path.c_str(), &id) != ERROR_SUCCESS) {
    return false;
  }
  auto c = condition(program);
  c.conditionValue.type = FWP_BYTE_BLOB_TYPE;
  c.conditionValue.byteBlob = id;
  filters.add(connect_v4, true, {c, to_port(53)});
  ::FwpmFreeMemory0(reinterpret_cast<void**>(&id));
  return true;
}

FWP_V6_ADDR_AND_MASK network(UINT8 first, UINT8 second, UINT8 length) {
  FWP_V6_ADDR_AND_MASK n{};
  n.addr[0] = first;
  n.addr[1] = second;
  n.prefixLength = length;
  return n;
}

bool add_filters(HANDLE engine, const GUID& sublayer, UINT64 tunnel, TrafficBlock::What what) {
  Filters filters(engine, sublayer);
  if (what.dns) {
    if (!permit_own_program(filters)) {
      return false;
    }
    for (const auto& layer : {connect_v4, connect_v6}) {
      filters.add(layer, true, {to_loopback()});
      filters.add(layer, true, {through(tunnel)});
      filters.add(layer, false, {to_port(53)});
    }
  }
  if (what.ipv6) {
    // The local network: link-local, multicast and private addresses. Finding neighbours and routers needs them.
    std::array local{network(0xfe, 0x80, 10), network(0xff, 0, 8), network(0xfc, 0, 7)};
    for (auto& n : local) {
      // Lookups stay blocked there as well, when they are.
      Conditions c{to_network(n)};
      if (what.dns) {
        auto other = to_port(53);
        other.matchType = FWP_MATCH_NOT_EQUAL;
        c.push_back(other);
      }
      filters.add(connect_v6, true, c);
    }
    filters.add(connect_v6, true, {to_loopback()});
    filters.add(connect_v6, true, {through(tunnel)});
    filters.add(connect_v6, false, {});
  }
  return filters.ok();
}

}

core::Result<std::unique_ptr<TrafficBlock>> TrafficBlock::start(std::uint64_t tunnel, What what) {
  std::wstring name = L"Roommate";
  FWPM_SESSION0 session{};
  session.displayData.name = name.data();
  session.flags = dynamic_session;
  HANDLE engine = nullptr;
  if (::FwpmEngineOpen0(nullptr, RPC_C_AUTHN_DEFAULT, nullptr, &session, &engine) != ERROR_SUCCESS) {
    return fail(Errc::io);
  }
  std::unique_ptr<TrafficBlock> out(new TrafficBlock(engine));
  FWPM_SUBLAYER0 sublayer{};
  sublayer.displayData.name = name.data();
  sublayer.weight = 0xffff;
  if (::CoCreateGuid(&sublayer.subLayerKey) != S_OK || ::FwpmTransactionBegin0(engine, 0) != ERROR_SUCCESS) {
    return fail(Errc::io);
  }
  if (::FwpmSubLayerAdd0(engine, &sublayer, nullptr) != ERROR_SUCCESS ||
      !add_filters(engine, sublayer.subLayerKey, tunnel, what) || ::FwpmTransactionCommit0(engine) != ERROR_SUCCESS) {
    ::FwpmTransactionAbort0(engine);
    return fail(Errc::io);
  }
  return out;
}

TrafficBlock::~TrafficBlock() { ::FwpmEngineClose0(engine_); }

}
