// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
// Checks the Fast Pair Message Stream parser against bytes captured from
// Scott's JBL VIBE BUDS (Dec 2026). No hardware needed:
//   ctest --test-dir build      or      ./build/lib/fastpair-check
#include <airprobe/fastpair_stream.h>

#include <cstdio>
#include <vector>

using namespace airprobe::fastpair;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main()
{
    // Exactly what the buds sent on connect, as one read.
    const std::vector<uint8_t> capture = {
        0x03, 0x01, 0x00, 0x03, 0xee, 0x59, 0xae,
        0x03, 0x02, 0x00, 0x06, 0x51, 0x1e, 0xc0, 0x36, 0x6c, 0x6b,
        0x03, 0x03, 0x00, 0x03, 0x64, 0x5a, 0x7f,
    };

    {
        StreamParser p;
        auto msgs = p.feed(capture);
        CHECK(msgs.size() == 3);
        CHECK(p.pending() == 0);
        CHECK(parse_model_id(msgs[0]) == "EE59AE");
        CHECK(!parse_battery(msgs[1]));
        auto b = parse_battery(msgs[2]);
        CHECK(b.has_value());
        CHECK(b->left.level == 100 && !b->left.charging);
        CHECK(b->right.level == 90 && !b->right.charging);
        CHECK(b->case_.has_value());
        CHECK(!b->case_->level.has_value());     // 0x7F is unknown, never 127%
        CHECK(b->case_->raw == 0x7f);
    }

    // Same bytes one at a time: RFCOMM may split anywhere.
    {
        StreamParser p;
        std::size_t got = 0;
        std::optional<BatteryReading> last;
        for (uint8_t byte : capture) {
            for (auto& m : p.feed({&byte, 1})) {
                ++got;
                if (auto b = parse_battery(m)) last = b;
            }
        }
        CHECK(got == 3);
        CHECK(last && last->right.level == 90);
    }

    // Charging bit, and a two-byte battery message with no case.
    {
        StreamParser p;
        const std::vector<uint8_t> m = {0x03, 0x03, 0x00, 0x02, 0xd0, 0x41};
        auto msgs = p.feed(m);
        CHECK(msgs.size() == 1);
        auto b = parse_battery(msgs[0]);
        CHECK(b && b->left.level == 80 && b->left.charging);
        CHECK(b && b->right.level == 65 && !b->right.charging);
        CHECK(b && !b->case_);
    }

    // Out-of-range percent is unknown, not a number.
    CHECK(!decode_battery_byte(0x65).level);    // 101
    CHECK(decode_battery_byte(0x00).level == 0);

    // A partial message waits; a nonsense length resets instead of hanging.
    {
        StreamParser p;
        const std::vector<uint8_t> half = {0x03, 0x03, 0x00, 0x03, 0x64};
        CHECK(p.feed(half).empty());
        CHECK(p.pending() == 5);
        StreamParser q;
        const std::vector<uint8_t> junk = {0xaa, 0x25, 0xff, 0xff};
        CHECK(q.feed(junk).empty());
        CHECK(q.pending() == 0);
    }

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("fastpair-check: all passed");
    return 0;
}
