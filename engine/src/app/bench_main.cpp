// openamp-bench: measures per-callback processing time of real graphs (NAM, IR,
// FX) at several block sizes, using the engine code path with synthetic DI input.
#include <iomanip>
#include <iostream>

#include "app/cli_util.h"
#include "engine.h"
#include "offline.h"

using namespace openamp;

int main(int argc, char** argv) {
  cli::Args args(argc, argv, {"json", "help"});
  if (args.has("help") || !args.has("graph")) {
    std::cout << "openamp-bench --graph G.json [--graph G2.json ...] [--blocks 32,64,128] [--seconds 20] [--rate 48000] "
                 "[--set node.param=v] [--json]\n";
    return args.has("help") ? 0 : 2;
  }
  try {
    const double rate = args.num("rate", 48000);
    const double seconds = args.num("seconds", 20);
    AudioData in;
    in.sampleRate = rate;
    in.channels = 1;
    in.data.push_back(synthGuitarDI(rate, seconds, 3));
    json results = json::array();
    if (!args.has("json"))
      std::cout << std::left << std::setw(28) << "graph" << std::setw(7) << "block" << std::setw(10) << "period" << std::setw(10)
                << "mean%" << std::setw(10) << "p99%" << std::setw(10) << "p99.9%" << std::setw(10) << "max%" << std::setw(10)
                << "xRT" << "rt-alloc\n";
    for (const auto& gpath : args.all("graph")) {
      for (const auto& b : cli::splitComma(args.get("blocks", "32,64,128"))) {
        const int block = std::stoi(b);
        EngineConfig cfg;
        cfg.sampleRate = rate;
        cfg.blockSize = block;
        cfg.startupMuteMs = 0;
        cfg.startupFadeMs = 0.02f;
        Engine engine(cfg);
        json g = cli::loadGraphFile(gpath);
        cli::applyOverrides(g, args.all("set"));
        engine.graph().apply(g);
        rtalloc::reset();
        OfflineStats st;
        renderOffline(engine, in, block, 0.0, &st);
        // Drop the first 0.5 s (cache warm-up) from the distribution.
        const std::size_t skip = std::min(st.callbackNs.size() / 4, std::size_t(0.5 * rate / block));
        std::vector<double> v(st.callbackNs.begin() + std::ptrdiff_t(skip), st.callbackNs.end());
        const auto p = percentiles(v);
        const double periodNs = 1e9 * block / rate;
        json r{{"graph", gpath},
               {"block", block},
               {"sample_rate", rate},
               {"period_us", periodNs / 1e3},
               {"mean_us", p.mean / 1e3},
               {"p99_us", p.p99 / 1e3},
               {"p999_us", p.p999 / 1e3},
               {"max_us", p.max / 1e3},
               {"mean_pct", 100 * p.mean / periodNs},
               {"p99_pct", 100 * p.p99 / periodNs},
               {"p999_pct", 100 * p.p999 / periodNs},
               {"max_pct", 100 * p.max / periodNs},
               {"realtime_factor", (double(st.frames) / rate) / (st.totalNs * 1e-9)},
               {"rt_allocations", rtalloc::count()}};
        results.push_back(r);
        if (!args.has("json")) {
          std::string name = std::filesystem::path(gpath).filename().string();
          std::cout << std::fixed << std::setprecision(1) << std::left << std::setw(28) << name << std::setw(7) << block
                    << std::setw(10) << (periodNs / 1e3) << std::setw(10) << r["mean_pct"].get<double>() << std::setw(10)
                    << r["p99_pct"].get<double>() << std::setw(10) << r["p999_pct"].get<double>() << std::setw(10)
                    << r["max_pct"].get<double>() << std::setw(10) << r["realtime_factor"].get<double>()
                    << rtalloc::count() << "\n";
        }
      }
    }
    if (args.has("json")) std::cout << results.dump(2) << "\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "openamp-bench: " << e.what() << "\n";
    return 1;
  }
}
