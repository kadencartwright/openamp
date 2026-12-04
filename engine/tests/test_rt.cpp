#include "helpers.h"

using namespace openamp;

TEST_CASE("SpscQueue is bounded FIFO") {
  SpscQueue<int> q(4);
  CHECK(q.capacity() == 4);
  for (int i = 0; i < 4; ++i) CHECK(q.push(i));
  CHECK_FALSE(q.push(99));
  int v;
  for (int i = 0; i < 4; ++i) {
    REQUIRE(q.pop(v));
    CHECK(v == i);
  }
  CHECK_FALSE(q.pop(v));
}

TEST_CASE("Smoothed ramps linearly to target") {
  Smoothed s;
  s.prepare(1000.0, 10.f, 0.f);  // 10 samples
  s.setTarget(1.f);
  float last = 0;
  for (int i = 0; i < 10; ++i) {
    const float v = s.next();
    CHECK(v > last);
    last = v;
  }
  CHECK(last == doctest::Approx(1.f));
  CHECK_FALSE(s.isSmoothing());
}

TEST_CASE("RtScope counts heap allocations on the audio thread only") {
  rtalloc::reset();
  auto alloc = [] {
    std::vector<int> v(100, 1);  // heap allocation the optimiser cannot elide
    asm volatile("" ::"r"(v.data()) : "memory");
  };
  alloc();
  CHECK(rtalloc::count() == 0);
  {
    RtScope rt;
    alloc();
  }
  CHECK(rtalloc::count() == 1);
  rtalloc::reset();
}

TEST_CASE("RetireQueue destroys on drain") {
  static int destroyed = 0;
  struct D {
    ~D() { ++destroyed; }
  };
  RetireQueue rq(8);
  rq.retire(new D);
  rq.retire(new D);
  CHECK(destroyed == 0);
  CHECK(rq.drain() == 2);
  CHECK(destroyed == 2);
}
