// openamp-engine: real-time daemon (JACK or virtual backend) + control socket.
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <csignal>
#include <iostream>
#include <memory>
#include <thread>

#include "app/cli_util.h"
#include "backend/virtual_backend.h"
#include "control_server.h"
#include "engine.h"
#ifdef OPENAMP_WITH_JACK
#include "backend/jack_backend.h"
#endif

using namespace openamp;

namespace {
std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

void usage() {
  std::cout << R"(openamp-engine - OpenAmp real-time audio engine

Usage: openamp-engine [options]
  --backend jack|virtual      audio backend (default: jack)
  --socket PATH               control socket (default: $XDG_RUNTIME_DIR/openamp/engine.sock)
  --graph FILE                initial graph JSON (default: pass-through)
  --inputs N --outputs N      engine channel counts (default 2 / 2)
  --block N                   internal block size (default: host buffer size)
  --no-mlock                  do not lock memory (mlockall)
  --duration SEC              exit after SEC seconds (tests); prints final telemetry JSON
  --telemetry-log SEC         print a telemetry JSON line to stderr every SEC seconds
 JACK:
  --jack-name NAME            client name (default openamp)
  --jack-server NAME          server name
  --connect-in  P1,P2         ports feeding in_1,in_2 ('|' joins several ports)
  --connect-out P1,P2         ports fed by out_1,out_2 ('|' joins several ports)
  --connect-midi P1,...       MIDI sources for midi_in (keyboards, foot controllers):
                              every port they match, added to the remembered ones;
                              '@hardware' = every physical MIDI source except
                              "Midi Through"
                              A port starting with '~' is a regex, e.g.
                              '~Scarlett.*capture_(FL|AUX0)'; autoconnect re-runs
                              when ports appear (USB hotplug)
  --routing-file PATH         remember the last-used connections here; a port
                              routed once follows them (restarts, re-plugging)
                              and the --connect-* specs only apply to ports
                              that never were
  --no-midi                   do not create the midi_in port
  --list-ports                print JACK ports as JSON and exit
 virtual:
  --rate HZ --buffer N        simulated device format (default 48000 / 64)
  --virtual-source S          silence|guitar|noise|sine:HZ|wav:PATH (default guitar)
  --virtual-record WAV        record outputs (up to --record-seconds, default 60)
  --no-rt                     do not request SCHED_FIFO for the virtual audio thread
)";
}
}  // namespace

int main(int argc, char** argv) {
  cli::Args args(argc, argv, {"no-mlock", "no-midi", "list-ports", "no-rt", "help"});
  if (args.has("help")) {
    usage();
    return 0;
  }
  try {
    const std::string backendName = args.get("backend", "jack");
    EngineConfig cfg;
    cfg.inputs = int(args.num("inputs", 2));
    cfg.outputs = int(args.num("outputs", 2));
    auto engine = std::make_unique<Engine>(cfg);
    std::unique_ptr<AudioBackend> backend;

    if (backendName == "virtual") {
      VirtualOptions vo;
      vo.sampleRate = args.num("rate", 48000);
      vo.bufferSize = int(args.num("buffer", 64));
      vo.source = args.get("virtual-source", "guitar");
      vo.recordPath = args.get("virtual-record");
      vo.recordSeconds = args.num("record-seconds", 60);
      vo.realtimePriority = !args.has("no-rt");
      backend = std::make_unique<VirtualBackend>(*engine, vo);
    } else if (backendName == "jack") {
#ifdef OPENAMP_WITH_JACK
      JackConfig jo;
      jo.clientName = args.get("jack-name", "openamp");
      jo.serverName = args.get("jack-server");
      if (args.has("connect-in")) jo.connectInputs = cli::splitComma(args.get("connect-in"));
      if (args.has("connect-out")) jo.connectOutputs = cli::splitComma(args.get("connect-out"));
      if (args.has("connect-midi")) jo.connectMidi = cli::splitComma(args.get("connect-midi"));
      jo.routingFile = args.get("routing-file");
      jo.midi = !args.has("no-midi");
      auto jb = std::make_unique<JackBackend>(*engine, jo);
      jb->open();
      if (args.has("list-ports")) {
        std::cout << jb->listPorts().dump(2) << "\n";
        return 0;
      }
      backend = std::move(jb);
#else
      throw std::runtime_error("built without JACK support");
#endif
    } else {
      throw std::runtime_error("unknown backend " + backendName);
    }
    if (backendName == "virtual") backend->open();

    engine->setSampleRate(backend->sampleRate());
    const int hostBlock = backend->bufferSize();
    engine->setBlockSize(args.has("block") ? int(args.num("block", 64)) : hostBlock);

    json graph = args.has("graph") ? cli::loadGraphFile(args.get("graph")) : cli::passthroughGraph();
    auto r = engine->graph().apply(graph);
    for (const auto& w : r.warnings) std::cerr << "warning: " << w.get<std::string>() << "\n";

    if (!args.has("no-mlock") && ::mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
      std::cerr << "note: mlockall failed (raise memlock limit for best RT behaviour)\n";

    ControlServer server(*engine, args.get("socket", ControlServer::defaultSocketPath()), backend->hooks());
    server.start();
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    backend->start();
    std::cerr << "openamp-engine " << OPENAMP_VERSION << ": " << backendName << " @ " << engine->sampleRate()
              << " Hz, host block " << hostBlock << ", internal block " << engine->blockSize() << ", socket "
              << server.socketPath() << "\n";

    const double duration = args.num("duration", 0);
    const double logEvery = args.num("telemetry-log", 0);
    const auto t0 = std::chrono::steady_clock::now();
    auto lastLog = t0;
    int exitCode = 0;
    while (!g_stop) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      backend->poll();
      if (!backend->alive()) {
        std::cerr << "openamp-engine: audio server went away; exiting so the service manager can restart us\n";
        exitCode = 3;
        break;
      }
      if (const double r = backend->changedSampleRate(); r > 0) {
        std::cerr << "openamp-engine: the audio graph changed sample rate (" << engine->sampleRate() << " -> " << r
                  << " Hz); exiting so the service manager restarts us at the new rate\n";
        exitCode = 3;
        break;
      }
      const auto now = std::chrono::steady_clock::now();
      if (duration > 0 && std::chrono::duration<double>(now - t0).count() >= duration) break;
      if (logEvery > 0 && std::chrono::duration<double>(now - lastLog).count() >= logEvery) {
        lastLog = now;
        json t = server.handle(json{{"cmd", "telemetry"}})["result"];
        t.erase("nodes");
        std::cerr << t.dump() << "\n";
      }
    }
    backend->stop();
    json final{{"status", server.handle(json{{"cmd", "status"}})["result"]}};
    server.stop();
    std::cout << final.dump() << "\n";
    return exitCode;
  } catch (const std::exception& e) {
    std::cerr << "openamp-engine: " << e.what() << "\n";
    return 1;
  }
}
