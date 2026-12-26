/* SPDX-License-Identifier: GPL-2.0 */
#include <arpa/inet.h>
#include <bpf/bpf.h>
#include <err.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "report.h"

struct Source {
    __be32 address;
    char ip[INET_ADDRSTRLEN];
    __u64 previousTotal, unblockAt;
    __u64 lastWindow, lastAlertWindow;
    unsigned lastPortCount;
};

static struct Source sources[maxSources];
static unsigned sourceCount;

static struct Source *findSource(__be32 address)
{
    for (unsigned i = 0; i < sourceCount; i++) {
        if (sources[i].address == address) {
            return &sources[i];
        }
    }

    if (sourceCount == maxSources) {
        errx(1, "The source table is full");
    }

    struct Source *source = &sources[sourceCount];
    sourceCount++;
    source->address = address;
    inet_ntop(AF_INET, &address, source->ip, sizeof(source->ip));
    return source;
}

static bool nextKey(int map, const void *previous, void *key)
{
    if (bpf_map_get_next_key(map, previous, key) == 0) {
        return true;
    }

    /* ENOENT is how the kernel tells us we reached the end of the map. */
    if (errno != ENOENT) {
        err(1, "Read map key");
    }
    return false;
}

static __u64 readTotal(struct Monitor *app, int map, __u32 key)
{
    if (bpf_map_lookup_elem(map, &key, app->perCpu)) {
        err(1, "Read counter");
    }

    __u64 total = 0;
    for (int cpu = 0; cpu < app->cpuCount; cpu++) {
        total += app->perCpu[cpu];
    }
    return total;
}

static void reportRates(struct Monitor *app, double seconds)
{
    __be32 address;
    __be32 *previous = NULL;

    while (nextKey(app->requestsByIp, previous, &address)) {
        previous = &address;
        struct Source *source = findSource(address);

        /* The kernel counters keep growing. Only count SYNs since the last sample. */
        __u64 total = readTotal(app, app->requestsByIp, address);
        __u64 newRequests = total - source->previousTotal;
        source->previousTotal = total;

        if (!newRequests) {
            continue;
        }

        double rate = newRequests / seconds;
        const char *event = rate > app->synLimit ? "RATE_ALERT" : "RATE";
        printf("%s %s source=%s new=%llu seconds=%.4f rate=%.2f limit=%u total=%llu",
               timestamp(), event, source->ip, newRequests, seconds, rate, app->synLimit, total);

        for (int cpu = 0; cpu < app->cpuCount; cpu++) {
            if (app->perCpu[cpu]) {
                printf(" cpu%d=%llu", cpu, app->perCpu[cpu]);
            }
        }
        putchar('\n');
    }
}

static void removeExpiredBlocks(int blockedUntil, __u64 now)
{
    for (unsigned i = 0; i < sourceCount; i++) {
        struct Source *source = &sources[i];
        if (!source->unblockAt || now < source->unblockAt) {
            continue;
        }

        if (bpf_map_delete_elem(blockedUntil, &source->address) && errno != ENOENT) {
            warn("%s REMOVE_FAILED source=%s", timestamp(), source->ip);
            continue;
        }

        source->unblockAt = 0;
        printf("%s BLOCK_EXPIRED source=%s\n", timestamp(), source->ip);
    }
}

static void blockSource(struct Monitor *app, struct Source *source)
{
    __u64 now = nowInNanoseconds();
    if (!app->blockSeconds || source->unblockAt > now) {
        return;
    }

    __u64 expiry = now + app->blockSeconds * oneSecond;
    if (bpf_map_update_elem(app->blockedUntil, &source->address, &expiry, BPF_ANY)) {
        warn("%s BLOCK_FAILED source=%s", timestamp(), source->ip);
        return;
    }
    source->unblockAt = expiry;

    /* XDP uses monotonic time. Show the local time on the terminal. */
    char until[40];
    time_t end = time(NULL) + app->blockSeconds;
    strftime(until, sizeof(until), "%Y-%m-%dT%H:%M:%S%z", localtime(&end));
    printf("%s BLOCK_APPLIED source=%s duration=%us until=%s\n",
           timestamp(), source->ip, app->blockSeconds, until);
}

static int compareVisits(const void *left, const void *right)
{
    const struct Visit *a = left, *b = right;

    if (a->window != b->window) {
        return a->window < b->window ? -1 : 1;
    }
    if (a->source != b->source) {
        return a->source < b->source ? -1 : 1;
    }
    return a->port - b->port;
}

static void reportOneSource(struct Monitor *app, const struct Visit *ports, unsigned count)
{
    struct Source *source = findSource(ports[0].source);
    __u64 window = ports[0].window;

    if (window == source->lastWindow && count == source->lastPortCount) {
        return;
    }
    source->lastWindow = window;
    source->lastPortCount = count;

    /* Print new ports as they arrive, but alert only once per source per window. */
    bool alert = count >= app->portLimit && window > source->lastAlertWindow;
    const char *event = alert ? "SCAN_ALERT" : "PORTS";
    printf("%s %s source=%s window=%llu length=%us distinct=%u limit=%u ports=",
           timestamp(), event, source->ip, window, app->windowSeconds, count, app->portLimit);

    for (unsigned i = 0; i < count; i++) {
        printf("%s%u", i ? "," : "", ports[i].port);
    }
    putchar('\n');

    if (alert) {
        source->lastAlertWindow = window;
        blockSource(app, source);
    }
}

static void reportPorts(struct Monitor *app, __u64 now)
{
    static struct Visit visits[maxVisits];
    struct Visit *previous = NULL;
    unsigned count = 0;

    /* Deleting a key during iteration can restart the walk. Read all keys first. */
    while (count < maxVisits && nextKey(app->visitedPorts, previous, &visits[count])) {
        previous = &visits[count];
        count++;
    }

    /* After sorting, ports for the same source and window sit next to each other. */
    qsort(visits, count, sizeof(*visits), compareVisits);
    unsigned first = 0;
    while (first < count) {
        unsigned end = first + 1;
        while (end < count && visits[end].source == visits[first].source &&
               visits[end].window == visits[first].window) {
            end++;
        }

        reportOneSource(app, &visits[first], end - first);
        first = end;
    }

    __u64 windowLength = app->windowSeconds * oneSecond;
    __u64 currentWindow = 1 + (now - app->startTime) / windowLength;
    for (unsigned i = 0; i < count && visits[i].window < currentWindow; i++) {
        if (bpf_map_delete_elem(app->visitedPorts, &visits[i])) {
            err(1, "Remove old port");
        }
    }
}

void reportActivity(struct Monitor *app, __u64 now, double elapsedSeconds)
{
    removeExpiredBlocks(app->blockedUntil, now);
    reportRates(app, elapsedSeconds);
    if (!app->rateOnly) {
        reportPorts(app, now);
    }

    static __u64 previous[numberOfCounters];
    __u64 totals[numberOfCounters];
    for (int i = 0; i < numberOfCounters; i++) {
        totals[i] = readTotal(app, app->traffic, i);
    }

    if (memcmp(totals, previous, sizeof(totals)) == 0) {
        return;
    }
    memcpy(previous, totals, sizeof(totals));
    printf("%s XDP_PASS=%llu XDP_DROP=%llu sourceErrors=%llu portErrors=%llu\n",
           timestamp(), totals[passed], totals[dropped], totals[sourceErrors], totals[portErrors]);
}
