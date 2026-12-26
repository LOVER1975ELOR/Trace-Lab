/* SPDX-License-Identifier: GPL-2.0 */
#pragma once

#include <linux/types.h>

#define oneSecond 1000000000ULL  /* nanoseconds */

enum { maxSources = 4096, maxVisits = 131072 };

/* These are the indexes in the traffic map. */
enum TrafficCounter {
    passed, dropped, sourceErrors, portErrors,
    numberOfCounters
};

struct Visit {
    __u64 window;
    __be32 source; /* IPv4 address in network byte order */
    __u16 port, reserved; /* The port is in host byte order. Leave reserved at zero. */
};

struct Settings {
    __u64 startTime, windowLength; /* A zero length turns off port tracking. */
    __u32 checkBlocks;
};
