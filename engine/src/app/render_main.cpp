// openamp-render: offline WAV rendering through the live engine code path.
#include <iostream>

#include "app/cli_util.h"
#include "audio_file.h"
#include "engine.h"
#include "offline.h"

using namespace openamp;

int main(int argc, char** argv) {
  cli::Args args(argc, argv, {"json", "help", "pcm24"});
  if (args.has("synth-ir")) {  // write a synthetic test IR and exit
    AudioData ir;
    ir.sampleRate = args.num("rate", 48000);
    ir.channels = 1;
    ir.data.push_back(synthCabIR(ir.sampleRate, args.num("ir-ms", 200)));
    writeAudioFile(args.get("synth-ir"), ir);
    return 0;
  }
  if (args.has("help") || !args.has("output")) {
    std::cout << R"(openamp-render --graph G.json (--input IN.wav | --synth guitar:SECONDS|sine:HZ:SECONDS)
              --output OUT.wav [--block 64] [--host-block N] [--rate 48000] [--tail SEC]
              [--inputs 2 --outputs 2] [--set node.param=value ...] [--pcm24] [--json]
)";
    return args.has("help") ? 0 : 2;
  }
  try {
    AudioData in;
    double rate = args.num("rate", 48000);
    if (args.has("input")) {
      in = readAudioFile(args.get("input"));
      rate = in.sampleRate;
    } else {
      const auto spec = cli::splitComma(args.get("synth", "guitar:5"));
      const std::string s = spec[0];
      in.sampleRate = rate;
      in.channels = 1;
      if (s.rfind("guitar:", 0) == 0) in.data.push_back(synthGuitarDI(rate, std::stod(s.substr(7))));
      else if (s.rfind("sine:", 0) == 0) {
        const auto c2 = s.find(':', 5);
        in.data.push_back(synthSine(rate, std::stod(s.substr(c2 + 1)), std::stod(s.substr(5, c2 - 5)), 0.25f));
      } else throw std::runtime_error("bad --synth");
    }
    EngineConfig cfg;
    cfg.sampleRate = rate;
    cfg.blockSize = int(args.num("block", 64));
    cfg.inputs = int(args.num("inputs", 2));
    cfg.outputs = int(args.num("outputs", 2));
    cfg.startupMuteMs = 0.f;
    cfg.startupFadeMs = 0.02f;
    Engine engine(cfg);
    json g = args.has("graph") ? cli::loadGraphFile(args.get("graph")) : cli::passthroughGraph();
    cli::applyOverrides(g, args.all("set"));
    auto r = engine.graph().apply(g);
    for (const auto& w : r.warnings) std::cerr << "warning: " << w.get<std::string>() << "\n";
    OfflineStats st;
    const int hostBlock = int(args.num("host-block", cfg.blockSize));
    AudioData out = renderOffline(engine, in, hostBlock, args.num("tail", 0.0), &st);
    writeAudioFile(args.get("output"), out, args.has("pcm24"));
    const auto p = percentiles(st.callbackNs);
    const double periodNs = 1e9 * hostBlock / rate;
    const auto tel = engine.telemetry();
    json report{{"frames", st.frames},
                {"seconds_audio", double(st.frames) / rate},
                {"seconds_cpu", st.totalNs * 1e-9},
                {"realtime_factor", (double(st.frames) / rate) / (st.totalNs * 1e-9)},
                {"callback_us", {{"mean", p.mean / 1e3}, {"p50", p.p50 / 1e3}, {"p99", p.p99 / 1e3}, {"max", p.max / 1e3}}},
                {"load_pct", {{"mean", 100 * p.mean / periodNs}, {"p99", 100 * p.p99 / periodNs}, {"max", 100 * p.max / periodNs}}},
                {"rt_allocations", tel.rtAllocs},
                {"graph", engine.graph().describe()}};
    if (args.has("json")) std::cout << report.dump(2) << "\n";
    else
      std::cerr << "rendered " << report["seconds_audio"] << " s in " << report["seconds_cpu"] << " s (x"
                << report["realtime_factor"] << " realtime), rt allocations: " << tel.rtAllocs << "\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "openamp-render: " << e.what() << "\n";
    return 1;
  }
}
