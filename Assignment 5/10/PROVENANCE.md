# Lab 10 source notes

The XDP program includes `vendor/xdp-tutorial/parsing_helpers.h` directly. This is the subset of [xdp-project/xdp-tutorial](https://github.com/xdp-project/xdp-tutorial/blob/4e2bf5658434e8ae12f281b9b182bb188766a319/common/parsing_helpers.h) used for Ethernet, VLAN, IPv4 and TCP headers. We removed unused protocol helpers and optional VLAN ID collection. The original license notice and both license texts are in the vendor directory.

The Lab 10 code is in `src/`. Clang builds the XDP object. During the build, `bpftool` generates a temporary C header that embeds that object. The executable uses libbpf to attach XDP and access its maps directly.

## Optional profiler used in Step 11.4

The system `bpftool` on this laptop is version 7.7.0. Its build lacks the skeleton needed by `prog profile`. Step 11.4 uses a separate `build/bpftool`, version 7.9.0 with libbpf 1.9. The rest of the lab still uses the system tools. The local copy came from `tools/bpf/bpftool` in the existing Linux source tree at commit `05441d697f7f9a927264f4058cbbc6a03dfcac9d`. The profiler implementation is in `skeleton/profiler.bpf.c` under that directory.

From Lab 10, check the local copy first.

```bash
./build/bpftool version
```

The tested build prints `features: skeletons`. If the local copy is missing, use the following commands with that Linux source tree. Adjust `LINUX` if the checkout is elsewhere. The build uses Clang, the C toolchain, libelf and zlib development headers and kernel BTF. It leaves the installed kernel and system bpftool unchanged.

```bash
LINUX=../../tools-codes-docs/linux
git -C "$LINUX" rev-parse HEAD
OUT=$(mktemp -d)
make -C "$LINUX/tools/bpf/bpftool" -j4 OUTPUT="$OUT/" \
  SKIP_LLVM=1 SKIP_LIBBFD=1 SKIP_CRYPTO=1 all
mkdir -p build
install -m 755 "$OUT/bpftool" build/bpftool
./build/bpftool version
```

If your installed bpftool already supports `prog profile`, you can use `sudo bpftool` in place of `sudo ./build/bpftool`. If the profiler is unavailable, skip Step 11.4 and keep the remaining performance and tracing steps. The monitor's `--profile` option uses kernel runtime accounting independently of the optional hardware profiler.
