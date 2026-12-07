// Unix-domain-socket control protocol (newline-delimited JSON). Runs entirely on
// non-RT threads: an I/O thread (poll loop, fast commands, telemetry push) and a
// worker thread for slow commands (graph builds, model/IR loads, LV2 scans).
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "engine.h"

namespace openamp {

struct BackendHooks {
  std::function<json()> status;
  std::function<json()> listPorts;
  std::function<json(const json&)> connect;  // {"from","to","disconnect"}
  // Ask the audio server for a period size (frames; 0 = back to its own).
  std::function<json(int)> setBufferSize;
};

class ControlServer {
 public:
  ControlServer(Engine& engine, std::string socketPath, BackendHooks hooks = {});
  ~ControlServer();
  void start();
  void stop();
  const std::string& socketPath() const { return path_; }
  // Synchronous dispatch, used by the worker and by in-process tests.
  json handle(const json& request);
  static std::string defaultSocketPath();

 private:
  struct Client {
    int fd = -1;
    std::string in, out;
    double telemetryHz = 0;
    double nextTelemetry = 0;
    bool midi = false;
  };
  struct Job {
    int clientFd;
    json request;
  };
  void ioLoop();
  void workerLoop();
  bool isFast(const std::string& cmd) const;
  void onLine(Client& c, const std::string& line);
  void queueSend(Client& c, const json& msg);
  void broadcast(const json& msg, bool midiOnly = false);
  void tick(double now);
  json dispatch(const json& req);

  Engine& engine_;
  std::string path_;
  BackendHooks hooks_;
  int listenFd_ = -1, wakeFd_ = -1;
  std::atomic<bool> running_{false};
  std::thread io_, worker_;
  std::map<int, Client> clients_;  // io thread only

  std::mutex jobsMutex_;
  std::condition_variable jobsCv_;
  std::deque<Job> jobs_;
  std::mutex outboxMutex_;
  std::deque<std::pair<int, json>> outbox_;  // fd -1 = broadcast

  std::mutex telemetryMutex_;
  json lastTelemetry_ = json::object();
  json lv2Cache_;
  bool rebuildQueued_ = false;
  int queuedRebuildBlock_ = 0;
  int failedRebuildBlock_ = 0;  // last auto-rebuild size that failed (not retried)
  double lastTelemetry_t = 0;
};

}  // namespace openamp
