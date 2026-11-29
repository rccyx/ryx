#ifndef RYX_TESTS_LIFETIME_PROBE_HPP
#define RYX_TESTS_LIFETIME_PROBE_HPP

struct LifetimeProbe
{
  int& alive;

  explicit LifetimeProbe(int& count)
      : alive(count)
  {
    ++alive;
  }

  LifetimeProbe(const LifetimeProbe&) = delete;
  LifetimeProbe& operator=(const LifetimeProbe&) = delete;

  ~LifetimeProbe()
  {
    --alive;
  }
};

#endif // RYX_TESTS_LIFETIME_PROBE_HPP
