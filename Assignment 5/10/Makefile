CLANG ?= clang
CC ?= cc
MULTIARCH := $(shell $(CC) -print-multiarch)
WARNINGS := -Wall -Wextra -Werror
CFLAGS ?= -O2 -g

.PHONY: all test clean
.DELETE_ON_ERROR:
all: build/monitor

build:
	mkdir -p build

build/monitor.bpf.o: src/monitor.bpf.c src/monitor.h vendor/xdp-tutorial/parsing_helpers.h | build
	$(CLANG) -O2 -g -target bpf $(WARNINGS) \
	    -I/usr/include/$(MULTIARCH) -isystem vendor/xdp-tutorial -c $< -o $@

# The generated header embeds the XDP object in the executable.
.INTERMEDIATE: build/monitor.skel.h
build/monitor.skel.h: build/monitor.bpf.o
	bpftool gen skeleton $< name lab10 > $@

build/monitor: src/monitor.c src/report.c src/report.h src/monitor.h build/monitor.skel.h
	$(CC) $(CFLAGS) $(WARNINGS) -Ibuild src/monitor.c src/report.c -lbpf -o $@

build/check: tests/check.c src/report.c src/report.h src/monitor.h build/monitor.skel.h
	$(CC) $(CFLAGS) $(WARNINGS) -Ibuild -Isrc tests/check.c src/report.c -lbpf -o $@

# Assignment 1 only. Assignment 2 requires real Nmap evidence.
test: build/check
	@set -e; result=$$(sudo ./build/check); echo "$$result"; \
	echo "$$result" | grep -Fq ' RATE source=192.0.2.2 new=40 '; \
	echo "$$result" | grep -Fq ' RATE_ALERT source=192.0.2.2 new=41 '; \
	echo 'PASS  Assignment 1 - SYN rate'
	@echo 'Assignment 2 requires separate Nmap evidence. See Steps 6-8.'

clean:
	$(RM) build/monitor build/monitor.bpf.o build/monitor.skel.h build/check
