#include "machine/web_server.hpp"

#include <algorithm>
#include <cctype>

#include "core/base/text.hpp"

namespace roommated {

namespace {

struct Directive {
  std::string name;
  std::vector<std::string> args;
  std::size_t start = 0;
  std::size_t end = 0;
  std::vector<Directive> block;
};

class Parser {
public:
  explicit Parser(const std::string& text) : t_(text) {}

  std::vector<Directive> parse() { return block(); }

private:
  void skip() {
    while (i_ < t_.size()) {
      if (std::isspace(static_cast<unsigned char>(t_[i_]))) {
        ++i_;
      } else if (t_[i_] == '#') {
        while (i_ < t_.size() && t_[i_] != '\n') {
          ++i_;
        }
      } else {
        break;
      }
    }
  }

  std::string word() {
    std::string w;
    while (i_ < t_.size()) {
      const char c = t_[i_];
      if (c == '"' || c == '\'') {
        ++i_;
        while (i_ < t_.size() && t_[i_] != c) {
          if (t_[i_] == '\\' && i_ + 1 < t_.size()) {
            ++i_;
          }
          w += t_[i_++];
        }
        ++i_;
      } else if (std::isspace(static_cast<unsigned char>(c)) || c == ';' || c == '{' || c == '}') {
        break;
      } else {
        w += t_[i_++];
      }
    }
    return w;
  }

  std::vector<Directive> block() {
    std::vector<Directive> out;
    for (;;) {
      skip();
      if (i_ >= t_.size()) {
        return out;
      }
      if (t_[i_] == '}') {
        ++i_;
        return out;
      }
      Directive d;
      d.start = i_;
      d.name = word();
      for (;;) {
        skip();
        if (i_ >= t_.size()) {
          return out;
        }
        if (t_[i_] == ';') {
          ++i_;
          break;
        }
        if (t_[i_] == '{') {
          ++i_;
          d.block = block();
          break;
        }
        if (t_[i_] == '}') {
          break;
        }
        const auto before = i_;
        d.args.push_back(word());
        if (i_ == before) {
          ++i_;
        }
      }
      d.end = i_;
      out.push_back(std::move(d));
    }
  }

  const std::string& t_;
  std::size_t i_ = 0;
};

using roommate::core::ascii_lower;

bool tls_on(const Directive& server, std::uint16_t on) {
  const auto port_text = std::to_string(on);
  for (const auto& d : server.block) {
    if (d.name != "listen") {
      continue;
    }
    bool port = false;
    bool ssl = false;
    for (const auto& a : d.args) {
      port = port || a == port_text || a.ends_with(":" + port_text);
      ssl = ssl || a == "ssl";
    }
    if (port && ssl) {
      return true;
    }
  }
  return false;
}

void servers(const std::vector<Directive>& ds, std::vector<const Directive*>& out) {
  for (const auto& d : ds) {
    if (d.name == "server" && !d.block.empty()) {
      out.push_back(&d);
    } else {
      servers(d.block, out);
    }
  }
}

}

std::map<std::filesystem::path, std::string> split_nginx_dump(const std::string& dump) {
  std::map<std::filesystem::path, std::string> files;
  static const std::string mark = "# configuration file ";
  std::string* current = nullptr;
  std::size_t pos = 0;
  while (pos < dump.size()) {
    auto end = dump.find('\n', pos);
    if (end == std::string::npos) {
      end = dump.size();
    }
    const std::string line = dump.substr(pos, end - pos);
    if (line.starts_with(mark) && line.ends_with(":")) {
      current = &files[line.substr(mark.size(), line.size() - mark.size() - 1)];
    } else if (current != nullptr) {
      *current += line + "\n";
    }
    pos = end + 1;
  }
  return files;
}

std::optional<CertFiles> nginx_site_cert(const std::map<std::filesystem::path, std::string>& files,
                                         const std::filesystem::path& conf_dir, const std::string& name,
                                         std::uint16_t port) {
  for (const auto& [file, text] : files) {
    const auto top = Parser(text).parse();
    std::vector<const Directive*> list;
    servers(top, list);
    for (const auto* s : list) {
      if (!tls_on(*s, port)) {
        continue;
      }
      bool named = false;
      CertFiles c;
      for (const auto& d : s->block) {
        if (d.name == "server_name") {
          named = named || std::any_of(d.args.begin(), d.args.end(),
                                       [&](const std::string& a) { return ascii_lower(a) == ascii_lower(name); });
        } else if (d.name == "ssl_certificate" && d.args.size() == 1) {
          c.cert = d.args[0];
        } else if (d.name == "ssl_certificate_key" && d.args.size() == 1) {
          c.key = d.args[0];
        }
      }
      if (!named || c.cert.empty() || c.key.empty() || c.cert.string().find('$') != std::string::npos ||
          c.key.string().find('$') != std::string::npos) {
        continue;
      }
      if (c.cert.is_relative()) {
        c.cert = conf_dir / c.cert;
      }
      if (c.key.is_relative()) {
        c.key = conf_dir / c.key;
      }
      return c;
    }
  }
  return std::nullopt;
}

std::vector<std::string> nginx_sites(const std::map<std::filesystem::path, std::string>& files, std::uint16_t port) {
  std::vector<std::string> out;
  for (const auto& [file, text] : files) {
    const auto top = Parser(text).parse();
    std::vector<const Directive*> list;
    servers(top, list);
    for (const auto* s : list) {
      const auto name = std::find_if(s->block.begin(), s->block.end(),
                                     [](const Directive& d) { return d.name == "server_name" && !d.args.empty(); });
      if (tls_on(*s, port) && name != s->block.end()) {
        out.push_back(name->args.front());
      }
    }
  }
  return out;
}

std::string nginx_lines(const std::string& path, const std::string& at) {
  const bool unix_socket = at.starts_with("unix:");
  return "# Roommate VPN: add these lines to your site's server block, then reload nginx.\n"
         "location = " +
         path +
         " {\n"
         "    proxy_pass " +
         (unix_socket ? "http://" + at + ":" : "http://" + at) +
         ";\n"
         "    proxy_http_version 1.1;\n"
         "    proxy_set_header Upgrade $http_upgrade;\n"
         "    proxy_set_header Connection \"upgrade\";\n"
         "    proxy_set_header X-Real-IP $remote_addr;\n"
         "    proxy_buffering off;\n"
         "    proxy_read_timeout 1d;\n"
         "    proxy_send_timeout 1d;\n"
         "}\n";
}

std::string caddy_lines(const std::string& domain, const std::string& path, const std::string& at) {
  const bool unix_socket = at.starts_with("unix:");
  return domain +
         " {\n"
         "    # Roommate VPN: add these lines to your site's block, then reload Caddy.\n"
         "    handle " +
         path +
         " {\n"
         "        reverse_proxy " +
         (unix_socket ? "unix/" + at.substr(5) : at) +
         " {\n"
         "            flush_interval -1\n"
         "        }\n"
         "    }\n"
         "}\n";
}

}
