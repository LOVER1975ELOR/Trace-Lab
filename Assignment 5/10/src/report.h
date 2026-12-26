/* SPDX-License-Identifier: GPL-2.0 */
#pragma once

#include <stdbool.h>
#include "monitor.h"

struct Monitor {
    unsigned synLimit, portLimit;
    unsigned windowSeconds, blockSeconds;
    bool rateOnly, profile;

    /* Keep the maps open between samples. */
    int requestsByIp, visitedPorts, blockedUntil, traffic;

    int cpuCount;
    __u64 *perCpu;
    __u64 startTime;
};

__u64 nowInNanoseconds(void);
const char *timestamp(void);
void reportActivity(struct Monitor *app, __u64 now, double elapsedSeconds);
