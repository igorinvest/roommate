// The server manager driven through its JSON requests, as the app drives it, with fake servers in
// place of SSH. Replies of the fake servers are roommated's own --json output.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>

#include <glaze/glaze.hpp>

#include "manager/manager.hpp"

namespace {

using namespace roommate::manager;
using namespace std::chrono_literals;

const std::string status_stopped =
    R"({"configured":true,"service":"inactive","running":false,"websocket":{"listen":"127.0.0.1:8080","path":"/t","domain":"","tls":false},"routing":"full","users":[{"name":"alice","enabled":true,"connected":0,"month":{"up":5,"down":7},"total":{"up":5,"down":7}}],"warnings":[]})";
const std::string status_running =
    R"({"configured":true,"service":"active","running":true,"reality":{"port":443,"cover":"www.example.com:443","server_name":"www.example.com"},"routing":"listed","users":[{"name":"alice","enabled":true,"connected":1,"month":{"up":1000,"down":2000},"total":{"up":1000,"down":2000}},{"name":"bob","enabled":true,"connected":0,"month":{"up":1,"down":2},"total":{"up":1,"down":2}}],"warnings":[]})";
const std::string status_not_set_up =
    R"({"configured":false,"service":"inactive","running":false,"users":[],"warnings":[]})";
const std::string status_broken =
    R"({"configured":false,"error":{"key":"line 1","message":"expected ']'","file":"/etc/roommate/server.toml"},"service":"inactive","running":false,"users":[],"warnings":[]})";
const std::string applied = R"({"state":"applied","closed":0,"text":"applied"})";

// One fake server: answers commands from a function, remembers what ran.
struct FakeServer {
  std::string fingerprint = "SHA256:fake-host-key";
  bool reachable = true;
  bool accepts_key = true;
  // How many of the next commands find the connection gone (before or after they started).
  int not_started = 0;
  int cut_off = 0;
  int connections = 0;
  std::function<Output(const std::string& cmd, std::string_view input)> answer;
  std::mutex m;
  std::vector<std::pair<std::string, std::string>> ran;
};

class FakeRunner : public Runner {
public:
  explicit FakeRunner(std::shared_ptr<FakeServer> s) : s_(std::move(s)) {}
  using Runner::run;
  std::expected<Output, SshError> run(const std::string& cmd, std::string_view input, std::chrono::seconds) override {
    if (!s_->reachable) {
      return std::unexpected(SshError{SshFail::closed, "connection lost"});
    }
    {
      std::lock_guard l(s_->m);
      if (s_->not_started > 0) {
        --s_->not_started;
        return std::unexpected(SshError{SshFail::not_started, "the connection ended"});
      }
      s_->ran.emplace_back(cmd, std::string(input));
      if (s_->cut_off > 0) {
        --s_->cut_off;
        return std::unexpected(SshError{SshFail::closed, "connection lost"});
      }
    }
    auto out = s_->answer(cmd, input);
    return out;
  }
  bool alive() const override { return s_->reachable; }

private:
  std::shared_ptr<FakeServer> s_;
};

Output ok(std::string out) { return Output{0, std::move(out), ""}; }

struct ManagerFlow : ::testing::Test {
  std::filesystem::path dir;
  std::map<std::string, std::shared_ptr<FakeServer>> servers;
  std::mutex m;
  std::condition_variable cv;
  std::vector<std::string> events;
  std::map<std::string, std::string> secrets;
  std::unique_ptr<Manager> manager;
  std::uint64_t next_id = 1;

  void SetUp() override {
    dir = std::filesystem::temp_directory_path() /
          ("manager-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    start();
  }
  void TearDown() override {
    manager.reset();
    std::filesystem::remove_all(dir);
  }

  void start() {
    Host h;
    h.event = [this](std::string_view json) {
      std::lock_guard l(m);
      events.emplace_back(json);
      cv.notify_all();
    };
    h.device_key = [] {
      std::array<std::uint8_t, 65> p{};
      p[0] = 4;
      for (std::size_t i = 1; i < p.size(); ++i) {
        p[i] = static_cast<std::uint8_t>(i);
      }
      return std::optional(p);
    };
    h.device_sign = [](std::string_view) { return std::optional<std::string>("der"); };
    h.secret_put = [this](const std::string& n, std::string_view d) {
      std::lock_guard l(m);
      secrets[n] = std::string(d);
      return true;
    };
    h.secret_get = [this](const std::string& n) -> std::optional<std::string> {
      std::lock_guard l(m);
      auto it = secrets.find(n);
      return it == secrets.end() ? std::nullopt : std::optional(it->second);
    };
    h.secret_delete = [this](const std::string& n) {
      std::lock_guard l(m);
      secrets.erase(n);
    };
    h.connect = [this](const Target& t, const Credentials& c, const std::string& pinned,
                       std::chrono::seconds) -> std::expected<SshConnection, SshError> {
      auto it = servers.find(t.host);
      if (it == servers.end() || !it->second->reachable) {
        return std::unexpected(SshError{SshFail::unreachable, "cannot connect to " + t.host});
      }
      auto s = it->second;
      if (!pinned.empty() && pinned != s->fingerprint) {
        return std::unexpected(SshError{SshFail::host_key_changed, "the server's identity changed"});
      }
      if (!s->accepts_key) {
        return std::unexpected(SshError{SshFail::refused, "no"});
      }
      if (c.key_file.empty() && c.public_blob.empty()) {
        return std::unexpected(SshError{SshFail::refused, "no key"});
      }
      ++s->connections;
      return SshConnection{std::make_unique<FakeRunner>(s), s->fingerprint};
    };
    manager = std::make_unique<Manager>(dir, "Test Mac", std::move(h));
  }

  std::shared_ptr<FakeServer> server(const std::string& host, std::string status = status_stopped) {
    auto s = std::make_shared<FakeServer>();
    s->answer = [status](const std::string& cmd, std::string_view) -> Output {
      if (cmd == "id -u") {
        return ok("0\n");
      }
      if (cmd == "roommated status --json") {
        return ok(status);
      }
      return Output{1, "", "unexpected: " + cmd};
    };
    servers[host] = s;
    return s;
  }

  // Sends a request and waits for its answer: {"result":…} or {"error":…}.
  std::string call(std::string body) {
    const auto id = next_id++;
    body.insert(1, "\"id\":" + std::to_string(id) + ",");
    const auto prefix = "{\"id\":" + std::to_string(id) + ",";
    manager->send(body);
    std::unique_lock l(m);
    std::string found;
    cv.wait_for(l, 5s, [&] {
      for (const auto& e : events) {
        if (e.starts_with(prefix)) {
          found = e;
          return true;
        }
      }
      return false;
    });
    return found;
  }

  // Waits until the server list shows `want` somewhere.
  bool wait_servers(const std::string& want) {
    std::unique_lock l(m);
    return cv.wait_for(l, 5s, [&] {
      for (auto it = events.rbegin(); it != events.rend(); ++it) {
        if (it->starts_with("{\"event\":\"servers\"")) {
          return it->find(want) != std::string::npos;
        }
      }
      return false;
    });
  }

  std::string add_and_trust(const std::string& host) {
    auto added =
        call(R"({"do":"servers.add","name":"S )" + host + R"(","host":")" + host + R"(","key":{"kind":"device"}})");
    EXPECT_NE(added.find("\"fingerprint\":\"SHA256:fake-host-key\""), std::string::npos) << added;
    const auto p = added.find("\"pending\":\"") + 11;
    const auto pending = added.substr(p, added.find('"', p) - p);
    auto trusted = call(R"({"do":"servers.trust","pending":")" + pending + "\"}");
    EXPECT_NE(trusted.find("\"result\""), std::string::npos) << trusted;
    const auto i = trusted.find("\"id\":\"", 10) + 6;
    return trusted.substr(i, trusted.find('"', i) - i);
  }
};

TEST_F(ManagerFlow, AddServerPinsItsIdentityAndShowsItsState) {
  server("10.0.0.1");
  const auto id = add_and_trust("10.0.0.1");
  EXPECT_TRUE(wait_servers("\"state\":\"stopped\""));
  auto list = manager->query(R"({"do":"servers.list"})");
  EXPECT_NE(list.find("\"fingerprint\":\"SHA256:fake-host-key\""), std::string::npos);
  EXPECT_NE(list.find("\"month\":{\"up\":5,\"down\":7}"), std::string::npos) << list;
  EXPECT_NE(list.find("\"link_address\":\"10.0.0.1\""), std::string::npos);
  EXPECT_NE(list.find("\"ready\":true"), std::string::npos);

  // Kept across a restart of the app.
  manager.reset();
  start();
  list = manager->query(R"({"do":"servers.list"})");
  EXPECT_NE(list.find(id), std::string::npos);

  // A server reinstalled (another host key) is refused, and says why.
  servers["10.0.0.1"]->fingerprint = "SHA256:another";
  call(R"({"do":"servers.refresh","server":")" + id + "\"}");
  EXPECT_TRUE(wait_servers("identity changed"));
}

TEST_F(ManagerFlow, DeadKeptConnectionIsOpenedAgain) {
  auto s = server("10.0.0.1");
  s->answer = [](const std::string& cmd, std::string_view) -> Output {
    if (cmd == "id -u") {
      return ok("0\n");
    }
    if (cmd.find("config list") != std::string::npos) {
      return ok(R"({"settings":[{"key":"log.level","kind":"text","help":"h","default":"info","set":false}]})");
    }
    return ok(status_running);
  };
  const auto id = add_and_trust("10.0.0.1");
  const auto request = R"({"do":"settings.list","server":")" + id + "\"}";
  auto lists = [&] {
    std::lock_guard l(s->m);
    return std::count_if(s->ran.begin(), s->ran.end(),
                         [](const auto& c) { return c.first.find("config list") != std::string::npos; });
  };

  // The command never started: a new connection, and the operator sees only the settings.
  const int before = s->connections;
  s->not_started = 1;
  auto r = call(request);
  EXPECT_NE(r.find("log.level"), std::string::npos) << r;
  EXPECT_EQ(s->connections, before + 1);
  EXPECT_EQ(lists(), 1);

  // Once only.
  s->not_started = 2;
  r = call(request);
  EXPECT_NE(r.find("\"kind\":\"connection\""), std::string::npos) << r;

  // It may have run: never repeated.
  s->cut_off = 1;
  r = call(request);
  EXPECT_NE(r.find("\"kind\":\"connection\""), std::string::npos) << r;
  EXPECT_EQ(lists(), 2);
}

TEST_F(ManagerFlow, RefusedKeySaysWhatToDo) {
  server("10.0.0.2")->accepts_key = false;
  auto r = call(R"({"do":"servers.add","host":"10.0.0.2","key":{"kind":"device"}})");
  EXPECT_NE(r.find("\"kind\":\"refused\""), std::string::npos) << r;
  EXPECT_NE(r.find("authorized_keys of root"), std::string::npos);
  r = call(R"({"do":"servers.add","host":"10.0.0.9","key":{"kind":"device"}})");
  EXPECT_NE(r.find("\"kind\":\"connection\""), std::string::npos) << r;
}

TEST_F(ManagerFlow, StatesFromStatus) {
  server("a", status_not_set_up);
  server("b", status_broken);
  auto c = server("c");
  c->answer = [](const std::string& cmd, std::string_view) -> Output {
    if (cmd == "id -u") {
      return ok("0\n");
    }
    return Output{127, "", "roommated: command not found"};
  };
  add_and_trust("a");
  add_and_trust("b");
  add_and_trust("c");
  auto list = manager->query(R"({"do":"servers.list"})");
  EXPECT_NE(list.find("\"state\":\"not_set_up\""), std::string::npos) << list;
  EXPECT_NE(list.find("\"state\":\"broken\",\"message\":\"expected ']'\""), std::string::npos) << list;
  EXPECT_NE(list.find("\"state\":\"not_installed\""), std::string::npos) << list;
}

TEST_F(ManagerFlow, SudoWorksOnAServerWithABrokenConfiguration) {
  auto s = server("e");
  s->answer = [](const std::string& cmd, std::string_view) -> Output {
    if (cmd == "id -u") {
      return ok("1000\n");
    }
    if (cmd == "sudo -n roommated status --json") {
      return Output{2, status_broken, ""};
    }
    return Output{1, "", "unexpected: " + cmd};
  };
  auto added = call(R"({"do":"servers.add","host":"e","user":"admin","key":{"kind":"device"}})");
  const auto p = added.find("\"pending\":\"") + 11;
  call(R"({"do":"servers.trust","pending":")" + added.substr(p, added.find('"', p) - p) + "\"}");
  auto list = manager->query(R"({"do":"servers.list"})");
  EXPECT_NE(list.find("\"access\":\"sudo\""), std::string::npos) << list;
  EXPECT_NE(list.find("\"state\":\"broken\""), std::string::npos) << list;
}

TEST_F(ManagerFlow, LoginWithoutSudoNeedsTheSudoersLine) {
  auto s = server("d");
  s->answer = [](const std::string& cmd, std::string_view) -> Output {
    if (cmd == "id -u") {
      return ok("1000\n");
    }
    return Output{1, "", "sudo: a password is required\n"};
  };
  auto added = call(R"({"do":"servers.add","host":"d","user":"admin","key":{"kind":"device"}})");
  const auto p = added.find("\"pending\":\"") + 11;
  call(R"({"do":"servers.trust","pending":")" + added.substr(p, added.find('"', p) - p) + "\"}");
  auto list = manager->query(R"({"do":"servers.list"})");
  EXPECT_NE(list.find("\"state\":\"needs_sudo\""), std::string::npos) << list;
  EXPECT_NE(list.find("admin ALL=(root) NOPASSWD: /usr/sbin/roommated"), std::string::npos);
}

TEST_F(ManagerFlow, AddUserOnSeveralServersReportsEach) {
  auto a = server("a");
  auto b = server("b", status_running);
  for (auto& s : {a, b}) {
    auto base = s->answer;
    s->answer = [base](const std::string& cmd, std::string_view in) -> Output {
      if (cmd.starts_with("roommated user add anna")) {
        return ok(R"({"user":{"name":"anna","enabled":true},"profile":"p","link":"roommate://import/x","applied":)" +
                  applied + "}");
      }
      return base(cmd, in);
    };
  }
  const auto ida = add_and_trust("a");
  const auto idb = add_and_trust("b");
  b->reachable = false;
  auto r = call(R"({"do":"users.add","servers":[")" + ida + R"(",")" + idb + R"("],"name":"anna"})");
  EXPECT_NE(r.find("\"ok\":true,\"link\":\"roommate://import/x\""), std::string::npos) << r;
  EXPECT_NE(r.find("\"ok\":false"), std::string::npos) << r;
  // The address in links: the SSH address for this server (REALITY listens everywhere).
  bool asked_with_address = false;
  for (const auto& [cmd, in] : a->ran) {
    asked_with_address |= cmd == "roommated user add anna --server a --json";
  }
  EXPECT_TRUE(asked_with_address);
  EXPECT_TRUE(wait_servers("\"state\":\"unreachable\""));

  auto bad = call(R"({"do":"users.add","servers":[")" + ida + R"("],"name":"Anna K"})");
  EXPECT_NE(bad.find("1-64 characters"), std::string::npos) << bad;
}

// The Website screen saves everything it changes with one command.
TEST_F(ManagerFlow, SeveralSettingsAreSavedTogether) {
  auto s = server("w");
  s->answer = [base = s->answer](const std::string& cmd, std::string_view in) -> Output {
    if (cmd ==
        "roommated config set quic.enabled false reality.enabled true reality.server_names 'a.test, b.test' --json") {
      return ok(
          R"({"key":"quic.enabled","set":true,"value":false,"default":"true","restart":true,"new_links":true,"users":["alice"]})");
    }
    if (cmd == "roommated config set reality.enabled true --json") {
      return Output{2, R"({"error":{"key":"reality.target","message":"required","file":""}})", ""};
    }
    return base(cmd, in);
  };
  const auto id = add_and_trust("w");
  auto r =
      call(R"({"do":"settings.set","server":")" + id +
           R"(","changes":{"reality.enabled":"true","reality.server_names":"a.test, b.test","quic.enabled":"false"}})");
  EXPECT_NE(r.find("\"restart_needed\":true"), std::string::npos) << r;
  EXPECT_NE(r.find("\"users\":[\"alice\"]"), std::string::npos) << r;
  r = call(R"({"do":"settings.set","server":")" + id + R"(","setting":"reality.enabled","value":"true"})");
  EXPECT_NE(r.find("\"key\":\"reality.target\""), std::string::npos) << r;
}

TEST_F(ManagerFlow, AddedServiceSaysWhenTheServerDidNotTakeIt) {
  auto s = server("c");
  s->answer = [base = s->answer](const std::string& cmd, std::string_view in) -> Output {
    if (cmd == "roommated catalog add 'Chat app' 'chat.test, AS64500' --json") {
      return Output{
          4,
          R"({"service":{"id":"chat-app","name":"Chat app","default":true,"domains":["chat.test"],"prefixes":0,"downloads":true,"ranges":0,"updated":0},"applied":{"state":"unreachable","closed":0,"text":"no answer"}})",
          ""};
    }
    if (cmd == "roommated catalog add Music music.test --list music --json") {
      return ok(
          R"({"service":{"id":"music","name":"Music","default":true,"domains":["music.test"],"prefixes":0,"downloads":false,"ranges":0,"updated":0,"addresses":[],"list":"music"},"applied":{"state":"applied","closed":0,"text":"applied"}})");
    }
    if (cmd == "roommated catalog remove music --json") {
      return Output{4, R"({"id":"music","applied":{"state":"unreachable","closed":0,"text":"no answer"}})", ""};
    }
    if (cmd == "roommated catalog remove gone --json") {
      return Output{2, R"({"error":{"key":"","message":"there is no service","file":""}})", ""};
    }
    if (cmd == "roommated catalog add Bad nonsense --json") {
      return Output{2, R"({"error":{"key":"","message":"not a site","file":""}})", ""};
    }
    return base(cmd, in);
  };
  const auto id = add_and_trust("c");
  auto r = call(R"({"do":"catalog.add","server":")" + id + R"(","name":"Chat app","value":"chat.test, AS64500"})");
  EXPECT_NE(r.find("\"id\":\"chat-app\""), std::string::npos) << r;
  EXPECT_NE(r.find("no answer\"}"), std::string::npos) << r;
  r = call(R"({"do":"catalog.add","server":")" + id + R"(","name":"Bad","value":"nonsense"})");
  EXPECT_NE(r.find("\"message\":\"not a site\""), std::string::npos) << r;
  r = call(R"({"do":"catalog.add","server":")" + id + R"(","name":"Music","value":"music.test","list":"music"})");
  EXPECT_NE(r.find("\"list\":\"music\""), std::string::npos) << r;
  r = call(R"({"do":"catalog.remove","server":")" + id + R"(","service":"music"})");
  EXPECT_NE(r.find("no answer\"}"), std::string::npos) << r;
  r = call(R"({"do":"catalog.remove","server":")" + id + R"(","service":"gone"})");
  EXPECT_NE(r.find("\"message\":\"there is no service\""), std::string::npos) << r;
}

// The SSH library fails on a command of more than about 35 KB.
TEST_F(ManagerFlow, LongListIsNotPutInTheCommand) {
  std::string sites;
  while (sites.size() < 500000) {
    sites += "site" + std::to_string(sites.size()) + ".test, ";
  }
  std::string got;
  auto s = server("c");
  s->answer = [&got, base = s->answer](const std::string& cmd, std::string_view in) -> Output {
    if (cmd.starts_with("roommated catalog add")) {
      EXPECT_EQ(cmd, "roommated catalog add Big - --json");
      got = std::string(in);
      return Output{2, R"({"error":{"key":"","message":"seen","file":""}})", ""};
    }
    return base(cmd, in);
  };
  const auto id = add_and_trust("c");
  const auto r = call(R"({"do":"catalog.add","server":")" + id + R"(","name":"Big","value":")" + sites + "\"}");
  EXPECT_NE(r.find("seen"), std::string::npos) << r.substr(0, 300);
  EXPECT_EQ(got, sites);
}

TEST_F(ManagerFlow, AccessListsDeviceKeysAndRemovesOne) {
  auto s = server("f");
  std::string keys =
      "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAILeh1MtSA7AloWHoclBLby0QO3XMey8UbeUxLcJVAJJg admin@laptop\n"
      "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDV9adt0W/DasxHlCdsxQofKoW50Fp6IoBBVQt4QaG8Z roommate-app Phone "
      "2026-12-01\n";
  s->answer = [&keys, base = s->answer](const std::string& cmd, std::string_view in) -> Output {
    if (cmd == "cat ~/.ssh/authorized_keys") {
      return ok(keys);
    }
    if (cmd.starts_with("umask 077 && cat > ~/.ssh/authorized_keys.roommate-new")) {
      keys = std::string(in);
      return ok("");
    }
    return base(cmd, in);
  };
  const auto id = add_and_trust("f");
  auto r = call(R"({"do":"access.list","server":")" + id + "\"}");
  EXPECT_NE(r.find("\"device\":\"Phone 2026-12-01\""), std::string::npos) << r;
  EXPECT_NE(r.find("\"others\":1"), std::string::npos);
  const auto f = r.find("\"fingerprint\":\"") + 15;
  const auto fp = r.substr(f, r.find('"', f) - f);
  r = call(R"({"do":"access.remove","server":")" + id + R"(","fingerprint":")" + fp + "\"}");
  EXPECT_NE(r.find("\"result\""), std::string::npos) << r;
  EXPECT_EQ(keys.find("Phone"), std::string::npos);
  EXPECT_NE(keys.find("admin@laptop"), std::string::npos);
}

TEST_F(ManagerFlow, QuickAnswers) {
  auto line = manager->query(R"({"do":"device_key.line","limited":true})");
  EXPECT_NE(line.find("command=\\\"/usr/sbin/roommated remote\\\",restrict ecdsa-sha2-nistp256 "), std::string::npos)
      << line;
  EXPECT_NE(line.find("roommate-app Test Mac "), std::string::npos);
  EXPECT_NE(manager->query(R"({"do":"user_name.check","name":"Anna K"})").find("\"ok\":false,"), std::string::npos);
  EXPECT_NE(manager->query(R"({"do":"device.suggested_name"})").find("\"name\":\"Test-Mac\""), std::string::npos);
}

}
