/* SPDX-License-Identifier: GPL-2.0 */
#include <arpa/inet.h>
#include <bpf/bpf.h>
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include "report.h"
#include "monitor.skel.h"

/* This test covers only the two one-second SYN samples. */
static unsigned second;

__u64 nowInNanoseconds(void)
{
    return second * oneSecond;
}

const char *timestamp(void)
{
    return "TEST";
}

int main(void)
{
    struct lab10 *program = lab10__open_and_load();
    if (!program) {
        errx(1, "Cannot load private test maps");
    }

    struct Monitor app = { .synLimit = 40, .rateOnly = true };
    app.requestsByIp = bpf_map__fd(program->maps.requestsByIp);
    app.traffic = bpf_map__fd(program->maps.traffic);
    app.cpuCount = libbpf_num_possible_cpus();
    if (app.cpuCount < 1) {
        errx(1, "Cannot count CPUs");
    }
    app.perCpu = calloc(app.cpuCount, sizeof(*app.perCpu));
    if (!app.perCpu) {
        err(1, "Allocate counters");
    }

    __be32 client = inet_addr("192.0.2.2");
    puts("SYN rate | 40 in one second, then 41 more");
    for (second = 1; second <= 2; second++) {
        app.perCpu[0] = 40;
        if (second == 2) {
            app.perCpu[app.cpuCount - 1] += 41;
        }
        if (bpf_map_update_elem(app.requestsByIp, &client, app.perCpu, BPF_ANY)) {
            err(1, "Set SYN total");
        }
        reportActivity(&app, nowInNanoseconds(), 1);
    }

    free(app.perCpu);
    lab10__destroy(program);
    return 0;
}
