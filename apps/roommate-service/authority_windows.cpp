#include "authority.hpp"

#include <map>
#include <utility>
#include <vector>

#include <openssl/rand.h>

#include "protocol.hpp"

// After our own headers: these make `interface` a word of the language.
#include <winsock2.h>

#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

namespace roommate::service {

namespace {

constexpr auto patience = std::chrono::minutes{2};

// Not from another computer. People signed in at this one may read and write (0x12019b), but not make a pipe of the
// same name themselves: the app would tell it the profile.
constexpr const wchar_t* pipe_access = L"D:P(D;;GA;;;NU)(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x12019b;;;IU)";

HANDLE handle_of(const uv_pipe_t& pipe) {
  uv_os_fd_t handle = nullptr;
  return uv_fileno(reinterpret_cast<const uv_handle_t*>(&pipe), &handle) == 0 ? handle : nullptr;
}

// What the system knows about whoever is at the other end.
class Token {
public:
  // The pipe tells it only after something was read from it.
  explicit Token(void* pipe) {
    if (pipe != nullptr && ::ImpersonateNamedPipeClient(pipe)) {
      ::OpenThreadToken(::GetCurrentThread(), TOKEN_QUERY, TRUE, &token_);
      if (!::RevertToSelf()) {
        ::TerminateProcess(::GetCurrentProcess(), 1);  // everything from here on would run as that user
      }
    }
  }
  ~Token() {
    if (token_ != nullptr) {
      ::CloseHandle(token_);
    }
  }
  Token(const Token&) = delete;
  Token& operator=(const Token&) = delete;

  bool in_group(WELL_KNOWN_SID_TYPE group) const {
    DWORD size = SECURITY_MAX_SID_SIZE;
    std::vector<BYTE> sid(size);
    BOOL member = FALSE;
    return token_ != nullptr && ::CreateWellKnownSid(group, nullptr, sid.data(), &size) &&
           ::CheckTokenMembership(token_, sid.data(), &member) && member;
  }

  // Not only a member of the group: the system has asked for consent and given this program the rights.
  bool administrator() const { return in_group(WinBuiltinAdministratorsSid) || in_group(WinLocalSystemSid); }

private:
  HANDLE token_ = nullptr;
};

std::string user_of_process(DWORD id) {
  std::string out;
  const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
  HANDLE token = nullptr;
  if (process != nullptr && ::OpenProcessToken(process, TOKEN_QUERY, &token)) {
    std::vector<std::uint64_t> memory(32);
    DWORD size = static_cast<DWORD>(memory.size() * sizeof(std::uint64_t));
    char* text = nullptr;
    if (::GetTokenInformation(token, TokenUser, memory.data(), size, &size) &&
        ::ConvertSidToStringSidA(reinterpret_cast<const TOKEN_USER*>(memory.data())->User.Sid, &text)) {
      out = text;
      ::LocalFree(text);
    }
    ::CloseHandle(token);
  }
  if (process != nullptr) {
    ::CloseHandle(process);
  }
  return out;
}

// The questions that wait for an administrator, by ticket. Used on the service's loop only.
std::map<std::string, std::weak_ptr<PermissionCheck::Answer>>& waiting() {
  static std::map<std::string, std::weak_ptr<PermissionCheck::Answer>> tickets;
  return tickets;
}

std::string new_ticket() {
  unsigned char bytes[16];
  RAND_bytes(bytes, sizeof(bytes));
  std::string out;
  for (const auto b : bytes) {
    out += "0123456789abcdef"[b >> 4];
    out += "0123456789abcdef"[b & 15];
  }
  return out;
}

}

// Only to share the connections out fairly; the rights come from the pipe, with each request.
std::optional<Peer> Peer::of(const uv_pipe_t& connection) {
  Peer p;
  p.pipe = handle_of(connection);
  ULONG process = 0;
  if (p.pipe == nullptr || !::GetNamedPipeClientProcessId(p.pipe, &process)) {
    return std::nullopt;
  }
  p.process = process;
  p.user = user_of_process(process);
  return p.user.empty() ? std::nullopt : std::optional(p);
}

bool open_to_users(uv_pipe_t& listener) {
  PSECURITY_DESCRIPTOR wanted = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(pipe_access, SDDL_REVISION_1, &wanted, nullptr)) {
    return false;
  }
  BOOL present = FALSE;
  BOOL by_default = FALSE;
  PACL list = nullptr;
  const HANDLE pipe = handle_of(listener);
  const bool ok =
      pipe != nullptr && ::GetSecurityDescriptorDacl(wanted, &present, &list, &by_default) && present &&
      ::SetSecurityInfo(pipe, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                        nullptr, nullptr, list, nullptr) == ERROR_SUCCESS;
  ::LocalFree(wanted);
  return ok;
}

const char* refusal(Right right) {
  return right == Right::use ? "Only people signed in at this computer can use Roommate."
                             : "This needs an administrator's approval.";
}

struct PermissionCheck::Question {
  std::string ticket;
  std::unique_ptr<core::Timer> give_up;
};

PermissionCheck::PermissionCheck() : question_(std::make_unique<Question>()) {}

std::unique_ptr<PermissionCheck> PermissionCheck::start(core::Loop& loop, const Peer& peer, Right right,
                                                        const Tell& tell, Answer answer) {
  std::unique_ptr<PermissionCheck> check(new PermissionCheck);
  check->answer_ = std::make_shared<Answer>(std::move(answer));
  const Token token(peer.pipe);
  const bool administrator = token.administrator();
  if (right == Right::use || administrator) {
    const bool allowed = administrator || (token.in_group(WinInteractiveSid) && !token.in_group(WinNetworkSid));
    loop.post([weak = std::weak_ptr(check->answer_), allowed] {
      if (const auto say = weak.lock()) {
        (*say)(allowed);
      }
    });
    return check;
  }
  auto& q = *check->question_;
  q.ticket = new_ticket();
  waiting()[q.ticket] = check->answer_;
  q.give_up = std::make_unique<core::Timer>(loop);
  q.give_up->start(patience, [weak = std::weak_ptr(check->answer_)] {
    if (const auto say = weak.lock()) {
      (*say)(false);
    }
  });
  tell(confirm_event(q.ticket));
  return check;
}

bool PermissionCheck::confirm(const Peer& peer, const std::string& ticket) {
  const auto found = waiting().find(ticket);
  if (found == waiting().end() || !Token(peer.pipe).administrator()) {
    return false;
  }
  const auto say = found->second.lock();
  waiting().erase(found);
  if (say) {
    (*say)(true);
  }
  return say != nullptr;
}

PermissionCheck::~PermissionCheck() { waiting().erase(question_->ticket); }

}
