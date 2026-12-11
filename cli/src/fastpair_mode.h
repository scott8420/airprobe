// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Scott Combs
#pragma once

#include <atomic>
#include <string>

// Runs `airprobe <MAC> --fastpair`. Returns the process exit code.
// duration 0 = until stop is set.
int run_fastpair(const std::string& mac, int duration, const std::atomic<bool>& stop);
