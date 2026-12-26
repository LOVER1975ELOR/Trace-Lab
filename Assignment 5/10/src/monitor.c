/* SPDX-License-Identifier: GPL-2.0 */
#include <bpf/bpf.h>
#include <err.h>
#include <getopt.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "report.h"
#include "monitor.skel.h"

static volatile sig_atomic_t stopping;

static void stopMonitor(int signalNumber)
{
    stopping = signalNumber;
}

/* XDP uses the same monotonic clock for windows and block expiry. */
__u64 nowInNanoseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * oneSecond + now.tv_nsec;
}

const char *timestamp(void)
{
    static char text[40];
    time_t now = time(NULL);
    strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S%z", localtime(&now));
    return text;
}

static void showHelp(void)
{
    puts("Usage: monitor INTERFACE [options]\n"
         "  --syn-threshold N    Alert above N SYNs per second (40)\n"
         "  --port-threshold N   Alert at N distinct TCP ports (50)\n"
         "  --window N           Fixed window in seconds (10)\n"
         "  --block N            Block IPv4 for N seconds (60, 0 disables)\n"
         "  --rate-only          Count SYNs only, without blocking\n"
         "  --profile            Measure XDP runtime and controller CPU\n"
         "  monitor --check      Verify the program without attaching it");
}

static unsigned readNumber(const char *text, int minimum, int maximum)
{
    char *end;
    long value = strtol(text, &end, 10);

    if (text == end || *end != '\0' || value < minimum || value > maximum) {
        errx(1, "Expected a number from %d to %d, got '%s'", minimum, maximum, text);
    }
    return value;
}

static const char *readOptions(int argc, char **argv, struct Monitor *app)
{
    static const struct option options[] = {
        {"syn-threshold", required_argument, NULL, 's'},
        {"port-threshold", required_argument, NULL, 'p'},
        {"window", required_argument, NULL, 'w'},
        {"block", required_argument, NULL, 'b'},
        {"rate-only", no_argument, NULL, 'r'},
        {"profile", no_argument, NULL, 'm'},
        {"check", no_argument, NULL, 'c'},
        {"help", no_argument, NULL, 'h'},
        {0}
    };

    int choice;
    while ((choice = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (choice) {
        case 's':
            app->synLimit = readNumber(optarg, 0, 1000000000);
            break;
        case 'p':
            app->portLimit = readNumber(optarg, 1, 65536);
            break;
        case 'w':
            app->windowSeconds = readNumber(optarg, 1, 86400);
            break;
        case 'b':
            app->blockSeconds = readNumber(optarg, 0, 86400);
            break;
        case 'r':
            app->rateOnly = true;
            break;
        case 'm':
            app->profile = true;
            break;
        case 'c':
            if (argc != 2) {
                errx(1, "Use --check by itself");
            }
            return NULL;
        case 'h':
            showHelp();
            exit(0);
        default:
            exit(1);
        }
    }

    if (argc - optind != 1) {
        errx(1, "Specify one lab interface. Use --help for options.");
    }
    return argv[optind];
}

static void startMonitor(struct lab10 *program, struct Monitor *app, unsigned interface)
{
    app->requestsByIp = bpf_map__fd(program->maps.requestsByIp);
    app->visitedPorts = bpf_map__fd(program->maps.visitedPorts);
    app->blockedUntil = bpf_map__fd(program->maps.blockedUntil);
    app->traffic = bpf_map__fd(program->maps.traffic);

    app->cpuCount = libbpf_num_possible_cpus();
    if (app->cpuCount <= 0) {
        errx(1, "Cannot read the number of possible CPUs");
    }

    app->perCpu = calloc(app->cpuCount, sizeof(*app->perCpu));
    if (!app->perCpu) {
        err(1, "Allocate CPU counters");
    }

    /* Set the rules before the first packet arrives. */
    app->startTime = nowInNanoseconds();
    struct Settings rules = {
        .startTime = app->startTime,
        .windowLength = app->rateOnly ? 0 : app->windowSeconds * oneSecond,
        .checkBlocks = !app->rateOnly && app->blockSeconds > 0
    };

    int settingsMap = bpf_map__fd(program->maps.settings);
    __u32 index = 0;
    if (bpf_map_update_elem(settingsMap, &index, &rules, BPF_ANY)) {
        err(1, "Set observation window");
    }

    program->links.watchTraffic = bpf_program__attach_xdp(program->progs.watchTraffic, interface);
    if (!program->links.watchTraffic) {
        err(1, "Attach XDP");
    }
}

static struct bpf_prog_info programInfo(int fd)
{
    struct bpf_prog_info info = {0};
    __u32 size = sizeof(info);

    if (bpf_prog_get_info_by_fd(fd, &info, &size)) {
        err(1, "Read XDP program information");
    }
    return info;
}

static void showCost(int fd, double elapsed, clock_t started)
{
    struct bpf_prog_info info = programInfo(fd);
    double cpuSeconds = (double)(clock() - started) / CLOCKS_PER_SEC;
    double cpuPercent = 100 * cpuSeconds / elapsed;

    printf("%s PROFILE seconds=%.3f controllerCPU=%.6fs (%.2f%% of one core) runs=%llu",
           timestamp(), elapsed, cpuSeconds, cpuPercent, info.run_cnt);

    if (info.run_cnt) {
        double timePerPacket = (double)info.run_time_ns / info.run_cnt;
        printf(" XDP=%.1f ns/packet", timePerPacket);
    }
    putchar('\n');
}

static void watchOncePerSecond(struct Monitor *app, int programFd)
{
    clock_t started = clock();
    __u64 previous = app->startTime;
    __u64 deadline = previous + oneSecond;

    while (!stopping) {
        struct timespec next = {
            .tv_sec = deadline / oneSecond,
            .tv_nsec = deadline % oneSecond
        };
        int error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        if (stopping) {
            break;
        }
        if (error) {
            errx(1, "Wait for the next sample: %s", strerror(error));
        }

        __u64 now = nowInNanoseconds();
        double sampleSeconds = (double)(now - previous) / oneSecond;
        reportActivity(app, now, sampleSeconds);
        previous = now;

        __u64 finished = nowInNanoseconds();
        if (app->profile) {
            double elapsed = (double)(finished - app->startTime) / oneSecond;
            showCost(programFd, elapsed, started);
        }

        /* Skip missed samples if reading the maps took longer than a second. */
        deadline += oneSecond;
        if (deadline <= finished) {
            deadline = finished + oneSecond;
        }
    }
}

int main(int argc, char **argv)
{
    struct Monitor app = {
        .synLimit = 40,
        .portLimit = 50,
        .windowSeconds = 10,
        .blockSeconds = 60
    };

    const char *device = readOptions(argc, argv, &app);
    unsigned interface = device ? if_nametoindex(device) : 0;
    if (device && !interface) {
        err(1, "Find interface %s", device);
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, stopMonitor);
    signal(SIGTERM, stopMonitor);

    struct lab10 *program = lab10__open_and_load();
    if (!program) {
        err(1, "Load XDP program and maps");
    }

    /* With --check we stop after the kernel verifier accepts the program. */
    if (!device) {
        lab10__destroy(program);
        puts("Kernel accepted the XDP program and its maps. No interface was changed.");
        return 0;
    }

    int stats = -1;
    if (app.profile) {
        stats = bpf_enable_stats(BPF_STATS_RUN_TIME);
        if (stats < 0) {
            err(1, "Enable BPF runtime statistics");
        }
    }

    startMonitor(program, &app, interface);
    int programFd = bpf_program__fd(program->progs.watchTraffic);
    printf("%s START interface=%s pid=%d programId=%u cpus=%d rateLimit=%u",
           timestamp(), device, getpid(), programInfo(programFd).id, app.cpuCount, app.synLimit);

    if (app.rateOnly) {
        puts(" rateOnly");
    } else {
        printf(" portLimit=%u window=%us block=%us\n",
               app.portLimit, app.windowSeconds, app.blockSeconds);
    }

    watchOncePerSecond(&app, programFd);

    lab10__destroy(program);
    if (stats >= 0) {
        close(stats);
    }
    free(app.perCpu);
    printf("%s STOP interface=%s\n", timestamp(), device);
    return 0;
}
