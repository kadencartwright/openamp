#include "control_server.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <vector>

#include "node_factory.h"

namespace openamp {

namespace {
double nowSeconds() { return double(monotonicNanos()) * 1e-9; }
constexpr std::size_t kMaxLine = 8 * 1024 * 1024;
constexpr std::size_t kMaxOutbuf = 16 * 1024 * 1024;
}  // namespace

std::string ControlServer::defaultSocketPath() {
  if (const char* rt = std::getenv("XDG_RUNTIME_DIR"); rt && *rt) return std::string(rt) + "/openamp/engine.sock";
  return "/tmp/openamp-" + std::to_string(getuid()) + "/engine.sock";
}

ControlServer::ControlServer(Engine& engine, std::string socketPath, BackendHooks hooks)
    : engine_(engine), path_(std::move(socketPath)), hooks_(std::move(hooks)) {}

ControlServer::~ControlServer() { stop(); }

void ControlServer::start() {
  namespace fs = std::filesystem;
  const fs::path dir = fs::path(path_).parent_path();
  if (!dir.empty()) {
    fs::create_directories(dir);
    ::chmod(dir.c_str(), 0700);
  }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (path_.size() >= sizeof(addr.sun_path)) throw std::runtime_error("socket path too long: " + path_);
  std::strncpy(addr.sun_path, path_.c_str(), sizeof(addr.sun_path) - 1);
  ::unlink(path_.c_str());
  listenFd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (listenFd_ < 0) throw std::runtime_error("socket(): " + std::string(strerror(errno)));
  const mode_t old = ::umask(0177);
  const int rc = ::bind(listenFd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
  ::umask(old);
  if (rc < 0) throw std::runtime_error("bind(" + path_ + "): " + std::string(strerror(errno)));
  ::chmod(path_.c_str(), 0600);
  if (::listen(listenFd_, 16) < 0) throw std::runtime_error("listen(): " + std::string(strerror(errno)));
  wakeFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  running_ = true;
  worker_ = std::thread([this] { workerLoop(); });
  io_ = std::thread([this] { ioLoop(); });
}

void ControlServer::stop() {
  if (!running_.exchange(false)) return;
  jobsCv_.notify_all();
  if (wakeFd_ >= 0) {
    const std::uint64_t one = 1;
    (void)!::write(wakeFd_, &one, sizeof(one));
  }
  if (worker_.joinable()) worker_.join();
  if (io_.joinable()) io_.join();
  for (auto& [fd, c] : clients_) ::close(fd);
  clients_.clear();
  if (listenFd_ >= 0) ::close(listenFd_);
  if (wakeFd_ >= 0) ::close(wakeFd_);
  listenFd_ = wakeFd_ = -1;
  ::unlink(path_.c_str());
}

bool ControlServer::isFast(const std::string& cmd) const {
  static const char* fast[] = {"ping", "status", "telemetry", "set_param", "set_params", "set_bypass", "mute", "tuner",
                               "subscribe", "get_graph", "describe", "catalog", "ports", "connect", "reset_dsp"};
  for (const char* f : fast)
    if (cmd == f) return true;
  return false;
}

void ControlServer::queueSend(Client& c, const json& msg) {
  if (c.out.size() > kMaxOutbuf) return;  // slow consumer: drop (it will be disconnected on next write error)
  c.out += msg.dump(-1, ' ', false, json::error_handler_t::replace);
  c.out += '\n';
}

void ControlServer::broadcast(const json& msg, bool midiOnly) {
  for (auto& [fd, c] : clients_)
    if (!midiOnly || c.midi) queueSend(c, msg);
}

void ControlServer::onLine(Client& c, const std::string& line) {
  json req;
  try {
    req = json::parse(line);
  } catch (const std::exception& e) {
    queueSend(c, json{{"ok", false}, {"error", std::string("invalid JSON: ") + e.what()}});
    return;
  }
  const std::string cmd = req.value("cmd", "");
  if (cmd == "subscribe") {
    c.telemetryHz = std::clamp(req.value("telemetry_hz", 0.0), 0.0, 60.0);
    c.midi = req.value("midi", c.midi);
    c.nextTelemetry = 0;
    queueSend(c, json{{"id", req.value("id", json())}, {"ok", true}, {"result", {{"telemetry_hz", c.telemetryHz}}}});
    return;
  }
  if (isFast(cmd)) {
    json resp = handle(req);
    queueSend(c, resp);
    return;
  }
  {
    std::lock_guard lk(jobsMutex_);
    jobs_.push_back(Job{c.fd, req});
  }
  jobsCv_.notify_one();
}

json ControlServer::handle(const json& req) {
  json resp{{"id", req.value("id", json())}};
  try {
    resp["result"] = dispatch(req);
    resp["ok"] = true;
  } catch (const std::exception& e) {
    resp["ok"] = false;
    resp["error"] = e.what();
  }
  return resp;
}

json ControlServer::dispatch(const json& req) {
  const std::string cmd = req.value("cmd", "");
  auto& gm = engine_.graph();
  auto needNode = [&](const json& r) {
    const std::string id = r.value("node", "");
    auto n = gm.node(id);
    if (!n) throw std::runtime_error("no such node '" + id + "'");
    return n;
  };
  auto setOne = [&](const json& r) {
    auto n = needNode(r);
    const std::string p = r.value("param", "");
    if (!r.contains("value") || !r["value"].is_number()) throw std::runtime_error("value must be a number");
    if (!n->setParam(p, r["value"].get<float>())) throw std::runtime_error("node '" + n->id() + "' has no param '" + p + "'");
  };

  if (cmd == "ping") return json{{"pong", true}, {"version", OPENAMP_VERSION}};
  if (cmd == "status") {
    json s{{"version", OPENAMP_VERSION},
           {"sample_rate", engine_.sampleRate()},
           {"block_size", engine_.blockSize()},
           {"inputs", engine_.numInputs()},
           {"outputs", engine_.numOutputs()},
           {"generation", engine_.liveGeneration()},
           {"muted", engine_.masterMute.load()}};
    if (hooks_.status) s["backend"] = hooks_.status();
    std::lock_guard lk(telemetryMutex_);
    s["telemetry"] = lastTelemetry_;
    return s;
  }
  if (cmd == "telemetry") {
    std::lock_guard lk(telemetryMutex_);
    return lastTelemetry_;
  }
  if (cmd == "catalog") return nodeCatalog();
  if (cmd == "get_graph") return gm.spec();
  if (cmd == "describe") return gm.describe();
  if (cmd == "set_param") {
    setOne(req);
    return json::object();
  }
  if (cmd == "set_bypass") {
    auto n = needNode(req);
    n->bypass.store(req.value("bypass", false) && n->bypassable());
    return json::object();
  }
  if (cmd == "set_params") {  // batch (scene changes): validated first, then applied
    const json changes = req.value("params", json::array());
    const json bypass = req.value("bypass", json::array());
    for (const auto& ch : changes) {
      auto n = needNode(ch);
      if (n->paramIndex(ch.value("param", "")) < 0) throw std::runtime_error("bad param in batch");
    }
    for (const auto& b : bypass) needNode(b);
    // A plugin preset sets many values at once: it goes first, so the
    // scene's own values for that block override it.
    for (const auto& ch : changes)
      if (ch.value("param", "") == "lv2_preset") setOne(ch);
    for (const auto& ch : changes)
      if (ch.value("param", "") != "lv2_preset") setOne(ch);
    for (const auto& b : bypass) {
      auto n = needNode(b);
      n->bypass.store(b.value("bypass", false) && n->bypassable());
    }
    return json{{"applied", changes.size() + bypass.size()}};
  }
  if (cmd == "tuner") {
    engine_.setTuner(req.value("on", true), req.value("channel", 0), req.value("mute", true));
    return json{{"on", engine_.tunerOn()}};
  }
  if (cmd == "mute") {
    engine_.masterMute.store(req.value("on", true));
    return json{{"muted", engine_.masterMute.load()}};
  }
  if (cmd == "ports") {
    if (!hooks_.listPorts) throw std::runtime_error("backend has no port listing");
    return hooks_.listPorts();
  }
  if (cmd == "connect") {
    if (!hooks_.connect) throw std::runtime_error("backend does not support connections");
    return hooks_.connect(req);
  }
  if (cmd == "reset_dsp") {  // per-block DSP peaks and overrun counts start again
    for (const auto& n : gm.nodes()) {
      n->dsp.nsPeak.store(0, std::memory_order_relaxed);
      n->dsp.overruns.store(0, std::memory_order_relaxed);
    }
    return json{{"reset", true}};
  }
  // ---- slow commands (worker thread)
  if (cmd == "host_buffer") {
    if (!hooks_.setBufferSize) throw std::runtime_error("this backend cannot change the host buffer");
    const json f = req.value("frames", json(0));
    if (!f.is_number_integer()) throw std::runtime_error("frames must be an integer");
    return hooks_.setBufferSize(f.get<int>());
  }
  if (cmd == "set_graph") {
    auto r = gm.apply(req.value("graph", json()), req.value("lenient_assets", false));
    return json{{"generation", r.generation}, {"warnings", r.warnings}, {"created", r.created},
                {"reused", r.reused}, {"failed_assets", r.failedAssets}};
  }
  if (cmd == "load_asset") {
    auto n = needNode(req);
    n->loadAsset(req.value("asset", json()));
    return json{{"node", n->describe()}};
  }
  if (cmd == "inspect") return inspectAsset(req.value("kind", ""), req.value("path", ""));
  if (cmd == "lv2_list") {
#ifdef OPENAMP_WITH_LV2
    if (lv2Cache_.is_null() || req.value("refresh", false)) lv2Cache_ = lv2ListPlugins();
    return lv2Cache_;
#else
    throw std::runtime_error("built without LV2 support");
#endif
  }
  if (cmd == "rebuild") {
    const json bs = req.value("block_size", json(engine_.blockSize()));
    if (!bs.is_number_integer()) throw std::runtime_error("block_size must be an integer");
    auto r = gm.rebuild(bs.get<int>());
    return json{{"generation", r.generation}, {"warnings", r.warnings}, {"failed_assets", r.failedAssets}};
  }
  throw std::runtime_error("unknown command '" + cmd + "'");
}

void ControlServer::workerLoop() {
  while (running_) {
    Job job;
    {
      std::unique_lock lk(jobsMutex_);
      jobsCv_.wait(lk, [&] { return !jobs_.empty() || !running_; });
      if (!running_) return;
      job = std::move(jobs_.front());
      jobs_.pop_front();
    }
    const std::string cmd = job.request.value("cmd", "");
    json resp = handle(job.request);
    {
      std::lock_guard lk(outboxMutex_);
      outbox_.emplace_back(job.clientFd, resp);
      if (resp.value("ok", false) && (cmd == "set_graph" || cmd == "load_asset" || cmd == "rebuild"))
        outbox_.emplace_back(-1, json{{"event", "graph"}, {"data", {{"generation", engine_.liveGeneration()}}}});
    }
    const std::uint64_t one = 1;
    (void)!::write(wakeFd_, &one, sizeof(one));
  }
}

void ControlServer::tick(double now) {
  engine_.collectGarbage();
  // Host changed its buffer size to something the plan cannot serve: rebuild.
  if (const int want = engine_.requestedBlockSize(); want > 0 && !rebuildQueued_) {
    engine_.clearRequestedBlockSize();
    // A size that already failed (or is unsupported) is not retried in a loop;
    // the output stays muted and the error is broadcast once.
    if (want == failedRebuildBlock_ || !GraphManager::validBlockSize(want)) {
      if (want != failedRebuildBlock_) {
        failedRebuildBlock_ = want;
        broadcast(json{{"event", "error"},
                       {"data", {{"ok", false}, {"error", "host buffer size " + std::to_string(want) +
                                                     " frames is not supported (use 16..4096, a multiple of 16)"}}}});
      }
    } else {
      rebuildQueued_ = true;
      queuedRebuildBlock_ = want;
      std::lock_guard lk(jobsMutex_);
      jobs_.push_back(Job{-1, json{{"cmd", "rebuild"}, {"block_size", want}}});
      jobsCv_.notify_one();
    }
  }
  if (now - lastTelemetry_t >= 1.0 / 30.0) {
    lastTelemetry_t = now;
    json t = engine_.telemetryJson(true);
    {
      std::lock_guard lk(telemetryMutex_);
      lastTelemetry_ = t;
    }
    for (auto& [fd, c] : clients_) {
      if (c.telemetryHz <= 0 || now < c.nextTelemetry) continue;
      c.nextTelemetry = now + 1.0 / c.telemetryHz;
      queueSend(c, json{{"event", "telemetry"}, {"data", t}});
    }
  }
  MidiEvent ev;
  while (engine_.midiIn().pop(ev)) {
    json data = json::array();
    for (int i = 0; i < ev.size; ++i) data.push_back(ev.data[i]);
    broadcast(json{{"event", "midi"}, {"data", data}}, true);
  }
}

void ControlServer::ioLoop() {
  std::vector<pollfd> fds;
  char buf[65536];
  while (running_) {
    fds.clear();
    fds.push_back({listenFd_, POLLIN, 0});
    fds.push_back({wakeFd_, POLLIN, 0});
    for (auto& [fd, c] : clients_) fds.push_back({fd, short(POLLIN | (c.out.empty() ? 0 : POLLOUT)), 0});
    ::poll(fds.data(), fds.size(), 10);
    if (!running_) break;
    if (fds[0].revents & POLLIN) {
      for (;;) {
        const int cfd = ::accept4(listenFd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) break;
        clients_[cfd] = Client{cfd};
      }
    }
    if (fds[1].revents & POLLIN) {
      std::uint64_t v;
      (void)!::read(wakeFd_, &v, sizeof(v));
    }
    {
      std::deque<std::pair<int, json>> out;
      {
        std::lock_guard lk(outboxMutex_);
        out.swap(outbox_);
      }
      for (auto& [fd, msg] : out) {
        if (fd == -1 && msg.contains("event"))
          broadcast(msg);
        else if (fd == -1) {  // internal job (rebuild) result
          rebuildQueued_ = false;
          failedRebuildBlock_ = msg.value("ok", false) ? 0 : queuedRebuildBlock_;
          if (!msg.value("ok", false)) broadcast(json{{"event", "error"}, {"data", msg}});
          else broadcast(json{{"event", "graph"}, {"data", {{"generation", engine_.liveGeneration()}, {"rebuilt", true}}}});
        } else if (auto it = clients_.find(fd); it != clients_.end())
          queueSend(it->second, msg);
      }
    }
    std::vector<int> dead;
    for (std::size_t i = 2; i < fds.size(); ++i) {
      auto it = clients_.find(fds[i].fd);
      if (it == clients_.end()) continue;
      Client& c = it->second;
      if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
        const ssize_t r = ::read(c.fd, buf, sizeof(buf));
        if (r <= 0 && !(r < 0 && (errno == EAGAIN || errno == EINTR))) {
          dead.push_back(c.fd);
          continue;
        }
        if (r > 0) {
          c.in.append(buf, std::size_t(r));
          std::size_t nl;
          while ((nl = c.in.find('\n')) != std::string::npos) {
            std::string line = c.in.substr(0, nl);
            c.in.erase(0, nl + 1);
            if (!line.empty()) onLine(c, line);
          }
          if (c.in.size() > kMaxLine) dead.push_back(c.fd);
        }
      }
      if (!c.out.empty()) {
        const ssize_t w = ::send(c.fd, c.out.data(), c.out.size(), MSG_NOSIGNAL);
        if (w > 0)
          c.out.erase(0, std::size_t(w));
        else if (w < 0 && errno != EAGAIN && errno != EINTR)
          dead.push_back(c.fd);
      }
    }
    for (int fd : dead) {
      ::close(fd);
      clients_.erase(fd);
    }
    tick(nowSeconds());
    // Flush data produced by tick() promptly.
    for (auto& [fd, c] : clients_)
      if (!c.out.empty()) {
        const ssize_t w = ::send(c.fd, c.out.data(), c.out.size(), MSG_NOSIGNAL);
        if (w > 0) c.out.erase(0, std::size_t(w));
      }
  }
}

}  // namespace openamp
