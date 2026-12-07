#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "helpers.h"

int main(int argc, char** argv) {
  doctest::Context ctx(argc, argv);
  const int rc = ctx.run();
  // Generated WAVs, SFZs, sockets: the per-run scratch directory goes too.
  std::error_code ec;
  std::filesystem::remove_all(openamp::test::tmpDir(), ec);
  return rc;
}
