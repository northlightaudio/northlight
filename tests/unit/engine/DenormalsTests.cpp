#include "engine/rt/Denormals.h"

#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
// Halves the smallest normal float: a denormal, or zero when they are flushed. The
// volatiles keep the arithmetic at run time and inside the caller's scope.
float halfOfSmallestNormal()
{
    volatile float smallest = std::numeric_limits<float>::min();
    volatile float half = smallest * 0.5f;
    return half;
}
} // namespace

TEST_CASE("Denormals are flushed inside the scope and kept again after it", "[engine][rt]")
{
    // Comparing a denormal would flush it too, so the checks wait until the scope ends.
    const float before = halfOfSmallestNormal();
    float inside = 1.0f;
    {
        const northlight::rt::ScopedFlushDenormals flush;
        inside = halfOfSmallestNormal();
    }
    const float after = halfOfSmallestNormal();
    CHECK(before > 0.0f);
    CHECK(inside == 0.0f);
    CHECK(after > 0.0f);
}
