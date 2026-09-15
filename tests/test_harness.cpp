// The harness's own tests.
//
// A suite whose name starts `harness_` runs only when named, so these never
// run as part of the ordinary suites. CTest runs `harness_crash` on its own
// and reads the output: the first test ends its process outright, and the run
// is correct only if that is reported as a crash and the second test still
// runs and passes.

#include "harness.h"

#include <cstdlib>

TEST(harness_crash, a_test_that_crashes_is_reported) {
    std::abort();
}

TEST(harness_crash, the_test_after_a_crash_still_runs) {
    CHECK(true);
}
