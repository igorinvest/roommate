#include "manager/connections.hpp"

#include "manager/answers.hpp"
#include "manager/keys.hpp"

namespace roommate::manager {

namespace {

constexpr std::chrono::seconds connect_timeout{15};

ManagerError no_key(std::string message) { return {Fail::connection, "", std::move(message)}; }

std::expected<SshConnection, SshError> connect_ssh(const Target& target, const Credentials& credentials,
                                                   const std::string& pinned, std::chrono::seconds timeout) {
  auto session = SshSession::open(target, credentials, pinned, timeout);
  if (!session) {
    return std::unexpected(session.error());
  }
  auto fingerprint = (*session)->fingerprint();
  return SshConnection{std::move(*session), std::move(fingerprint)};
}

Got<Credentials> device_credentials(const Host& host) {
  const auto point = host.device_key ? host.device_key() : std::nullopt;
  if (!point) {
    return std::unexpected(no_key("this device has no key for servers"));
  }
  Credentials c;
  c.public_blob = p256_blob(*point);
  c.sign = [sign = host.device_sign](std::string_view data) -> std::optional<std::string> {
    const auto der = sign ? sign(data) : std::nullopt;
    if (!der) {
      return std::nullopt;
    }
    return ssh_ecdsa_signature(std::span(reinterpret_cast<const std::uint8_t*>(der->data()), der->size()));
  };
  return c;
}

Got<Credentials> file_credentials(const Host& host, const std::string& id, std::string secret) {
  if (secret.empty()) {
    auto stored = host.secret_get ? host.secret_get(key_file_secret(id)) : std::nullopt;
    if (!stored) {
      return std::unexpected(
          no_key("the key file for this server is no longer on this device; remove the server and add it again"));
    }
    secret = std::move(*stored);
  }
  KeySpec spec;
  (void)glz::read<lenient>(spec, secret);
  Credentials c;
  c.key_file = spec.text;
  c.passphrase = spec.passphrase;
  return c;
}

}

class Connections::ForRequest final : public Runner {
public:
  ForRequest(Connections& connections, const ServerRecord& r, std::shared_ptr<Runner> runner)
      : connections_(connections), record_(r), runner_(std::move(runner)) {}

  using Runner::run;
  std::expected<Output, SshError> run(const std::string& command, std::string_view input,
                                      std::chrono::seconds limit) override {
    auto out = runner_->run(command, input, limit);
    if (out || out.error().kind != SshFail::not_started || reopened_) {
      return out;
    }
    reopened_ = true;
    connections_.drop(record_.id);
    auto next = connections_.get(record_);
    if (!next) {
      return std::unexpected(SshError{next.error().ssh, next.error().message});
    }
    runner_ = std::move(*next);
    return runner_->run(command, input, limit);
  }
  bool alive() const override { return runner_->alive(); }

private:
  Connections& connections_;
  ServerRecord record_;
  std::shared_ptr<Runner> runner_;
  bool reopened_ = false;
};

Connections::Connections(const Host& host) : connect_(host.connect ? host.connect : connect_ssh), host_(host) {}

Got<Credentials> Connections::credentials(const KeyRef& key, const std::string& key_secret) const {
  return key.kind == KeySource::device ? device_credentials(host_) : file_credentials(host_, key.id, key_secret);
}

std::expected<SshConnection, SshError> Connections::open(const Target& target, const Credentials& credentials,
                                                         const std::string& pinned) const {
  return connect_(target, credentials, pinned, connect_timeout);
}

Got<std::shared_ptr<Runner>> Connections::get(const ServerRecord& r) {
  {
    std::lock_guard lock(mutex_);
    if (auto it = kept_.find(r.id); it != kept_.end() && it->second->alive()) {
      return it->second;
    }
    kept_.erase(r.id);
  }
  auto with = credentials(r.key);
  if (!with) {
    return std::unexpected(with.error());
  }
  auto opened = open(Target{r.host, r.port, r.user}, *with, r.host_key);
  if (!opened) {
    return std::unexpected(from_ssh(opened.error()));
  }
  std::shared_ptr<Runner> runner = std::move(opened->runner);
  keep(r.id, runner);
  return runner;
}

Got<std::unique_ptr<Runner>> Connections::get_for_request(const ServerRecord& r) {
  auto runner = get(r);
  if (!runner) {
    return std::unexpected(runner.error());
  }
  return std::make_unique<ForRequest>(*this, r, std::move(*runner));
}

void Connections::keep(const std::string& id, std::shared_ptr<Runner> runner) {
  std::lock_guard lock(mutex_);
  kept_[id] = std::move(runner);
}

void Connections::drop(const std::string& id) {
  std::lock_guard lock(mutex_);
  kept_.erase(id);
}

}
