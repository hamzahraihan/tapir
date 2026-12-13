#include <doctest.h>
#include "util/details_layout.h"

using tapir::details_layout::kWidthDip;
using tapir::details_layout::partition;
using tapir::details_layout::Widths;

TEST_CASE("partition gives the whole width to the list when the pane is off") {
    const Widths widths = partition(680, false);
    CHECK(widths.listDip == 680);
    CHECK(widths.paneDip == 0);
}

TEST_CASE("partition reserves the pane width when enabled") {
    const Widths widths = partition(680, true);
    CHECK(widths.listDip == 680 - kWidthDip);
    CHECK(widths.paneDip == kWidthDip);
    CHECK(kWidthDip == 280);
}

TEST_CASE("AB8/AD10d pane width scales with the text factor, clamped at 2.0x") {
    const Widths at1 = partition(680, true, 1.0f);
    CHECK(at1.paneDip == 280);
    const Widths at15 = partition(680, true, 1.5f);
    CHECK(at15.paneDip == 420);
    CHECK(at15.listDip == 260);
    const Widths at2 = partition(680, true, 2.0f);
    CHECK(at2.paneDip == 560);
    const Widths off = partition(680, false, 2.0f);
    CHECK(off.paneDip == 0);
    CHECK(off.listDip == 680);
}

TEST_CASE("partition keeps the whole width when the total is too narrow") {
    const Widths narrow = partition(200, true);
    CHECK(narrow.listDip == 200);
    CHECK(narrow.paneDip == 0);

    const Widths exact = partition(kWidthDip, true);
    CHECK(exact.listDip == kWidthDip);
    CHECK(exact.paneDip == 0);
}
