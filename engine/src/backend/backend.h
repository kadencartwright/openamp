#pragma once
#include <string>

#include "control_server.h"
#include "engine.h"

namespace openamp {

class AudioBackend {
 public:
  virtual ~AudioBackend() = default;
  // Opens the device/server and reports its format; the engine is configured
  // with these values before any graph is built.
  virtual void open() = 0;
  virtual double sampleRate() const = 0;
  virtual int bufferSize() const = 0;
  virtual void start() = 0;  // begins calling Engine::process on an RT thread
  virtual void stop() = 0;
  virtual json status() const = 0;
  virtual BackendHooks hooks() { return BackendHooks{[this] { return status(); }, {}, {}}; }
  // Called from the main (non-RT) thread every ~50 ms: housekeeping such as
  // re-running autoconnect after a device appears.
  virtual void poll() {}
  // False once the audio server has gone away (the process should exit so the
  // service manager restarts it).
  virtual bool alive() const { return true; }
};

}  // namespace openamp
