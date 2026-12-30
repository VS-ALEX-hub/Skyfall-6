#include "common/causal_trace.h"
#include "hle/vkhost/host_resource_policy.h"

#include <cstdlib>
#include <cstdio>

int main() {
  _putenv_s("GDK_CAUSAL_TRACE", "1");
  for (uint64_t i = 1; i <= 2100; ++i) gdk::causal_trace::record(gdk::causal_trace::Kind::present, i, i + 1, i + 2);
  const auto events = gdk::causal_trace::recent(5000);
  if (gdk::causal_trace::total_recorded() != 2100 || events.size() != 2048 || events.front().sequence != 53 ||
      events.back().sequence != 2100 || events.front().a != 53 || events.back().a != 2100) {
    std::fprintf(stderr, "causal trace ring ordering/wrap test failed\n");
    return 1;
  }
  using gdk::hle::vkhost::strict_host_image_extent_allowed;
  if (!strict_host_image_extent_allowed(1920, 1080) || strict_host_image_extent_allowed(3840, 2160) ||
      strict_host_image_extent_allowed(1921, 1080) || strict_host_image_extent_allowed(1920, 1081)) {
    std::fprintf(stderr, "strict host image extent policy test failed\n");
    return 1;
  }
  std::puts("causal trace ring and strict host image policy tests passed");
  return 0;
}
