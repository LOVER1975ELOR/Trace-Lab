/* SPDX-License-Identifier: GPL-2.0 */
#include <linux/bpf.h>
#include <linux/errno.h>
#include <linux/in.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_endian.h>
#include "parsing_helpers.h"
#include "monitor.h"

#define defineMap(name, kind, capacity, keyType, valueType) \
    struct { \
        __uint(type, kind); \
        __uint(max_entries, capacity); \
        __type(key, keyType); \
        __type(value, valueType); \
    } name SEC(".maps")

defineMap(requestsByIp, BPF_MAP_TYPE_PERCPU_HASH, maxSources, __be32, __u64);
defineMap(visitedPorts, BPF_MAP_TYPE_HASH, maxVisits, struct Visit, __u8);
defineMap(blockedUntil, BPF_MAP_TYPE_HASH, maxSources, __be32, __u64);

defineMap(traffic, BPF_MAP_TYPE_PERCPU_ARRAY, numberOfCounters, __u32, __u64);
defineMap(settings, BPF_MAP_TYPE_ARRAY, 1, __u32, struct Settings);

static __always_inline void countPacket(__u32 reason)
{
    __u64 *total = bpf_map_lookup_elem(&traffic, &reason);
    if (total) {
        (*total)++;
    }
}

static __always_inline void recordRequest(__be32 source, __u16 port,
                                         const struct Settings *rules)
{
    __u64 *requests = bpf_map_lookup_elem(&requestsByIp, &source);

    if (!requests) {
        /* Another CPU might create the same entry before we insert it. */
        __u64 zero = 0;
        bpf_map_update_elem(&requestsByIp, &source, &zero, BPF_NOEXIST);

        requests = bpf_map_lookup_elem(&requestsByIp, &source);
        if (!requests) {
            countPacket(sourceErrors);
            return;
        }
    }

    /* Every SYN counts, even when the same port is contacted again. */
    (*requests)++;

    __u64 windowLength = rules->windowLength;
    if (!windowLength) {
        return;
    }

    __u64 elapsed = bpf_ktime_get_ns() - rules->startTime;
    struct Visit visit = {
        .window = 1 + elapsed / windowLength,
        .source = source,
        .port = port
    };

    /* EEXIST means we already counted this port for this source and window. */
    __u8 present = 1;
    long result = bpf_map_update_elem(&visitedPorts, &visit, &present, BPF_NOEXIST);
    if (result && result != -EEXIST) {
        countPacket(portErrors);
    }
}

static __always_inline int inspectPacket(struct xdp_md *packet)
{
    struct hdr_cursor cursor = { .pos = (void *)(long)packet->data };
    void *end = (void *)(long)packet->data_end;
    struct ethhdr *ethernet;
    struct iphdr *ip;
    struct tcphdr *tcp;

    if (parse_ethhdr(&cursor, end, &ethernet) != bpf_htons(ETH_P_IP)) {
        return XDP_PASS;
    }

    int protocol = parse_iphdr(&cursor, end, &ip);
    if (protocol < 0 || ip->version != 4) {
        return XDP_PASS;
    }

    __u32 index = 0;
    struct Settings *rules = bpf_map_lookup_elem(&settings, &index);
    if (!rules) {
        return XDP_PASS;
    }

    /* A block applies to all IPv4 traffic, so check it before filtering for TCP. */
    __be32 source = ip->saddr;
    if (rules->checkBlocks) {
        __u64 *expiry = bpf_map_lookup_elem(&blockedUntil, &source);
        if (expiry && bpf_ktime_get_ns() < *expiry) {
            return XDP_DROP;
        }
    }

    /* The low 14 bits hold the More Fragments flag and fragment offset. */
    const unsigned fragmentBits = (1u << 14) - 1;
    if (protocol != IPPROTO_TCP || (bpf_ntohs(ip->frag_off) & fragmentBits)) {
        return XDP_PASS;
    }

    int tcpLength = parse_tcphdr(&cursor, end, &tcp);
    if (tcpLength < 0 || !tcp->syn || tcp->ack) {
        return XDP_PASS;
    }

    unsigned ipLength = bpf_ntohs(ip->tot_len);
    unsigned headerBytes = ip->ihl * 4 + tcpLength;
    if (ipLength < headerBytes || ipLength > end - (void *)ip) {
        return XDP_PASS;
    }

    recordRequest(source, bpf_ntohs(tcp->dest), rules);
    return XDP_PASS;
}

SEC("xdp")
int watchTraffic(struct xdp_md *packet)
{
    int action = inspectPacket(packet);
    countPacket(action == XDP_DROP ? dropped : passed);
    return action;
}

char LICENSE[] SEC("license") = "GPL";
