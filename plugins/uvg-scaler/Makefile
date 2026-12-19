# uvg-scaler - the paravirt scaler device (PCI 106b:1a0b, one virtqueue) for the stock arm64 guest kext
# AppleM2ScalerParavirtDriver (apple-virgl lane L156 design, block B1).  Standalone build + native tests, as the
# apple-videotoolbox plugin.  Needs the top-level vendored libvfio-user (make vfu).
#
#   make test     build + run every native test (no VM, no GPU; the executor is a USC1 socket double)
#   make plugin   build build/uvg-scaler.so
#   make gates    the shipped-object gates: exports exactly qdp_plugin_v1, RUNPATH $ORIGIN-only, ABI = qdp.h; no trailing
#                 whitespace in this directory's sources and data (git diff --check)
#   make stage STAGE=dir        the package layout: STAGE/qdev/plugins/uvg-scaler.so, STAGE/qdev/lib/libvfio-user.so.0
#                 (VFU_LIBDIR's, RUNPATH removed with PATCHELF)
#   make stage-check STAGE=dir  stage, then stage-check.sh: every NEEDED resolves (libvfio-user.so.0 from the stage);
#                 SYSROOT=<target sysroot> and LOADER=<loader command prefix> for a cross stage (stage-check.sh)
#   make clean
#
# Cross (aarch64): CC="clang-20 --target=aarch64-linux-gnu --sysroot=..." VFU_LIBDIR=<aarch64 libvfio-user> make plugin

CC         ?= cc
SHELL      := /bin/bash
CFLAGS     ?= -O2 -g -Wall -Wextra -std=gnu11
QDP_INC    := -I../..
VFU_INC    := -I../../third_party/libvfio-user/include
VFU_LIBDIR ?= ../../build/vfu/lib
BUILD      ?= build
NM         ?= llvm-nm-20
READELF    ?= llvm-readelf-20
SCRATCH    ?= /tmp
# the package layout of the VT plugin: qdev/plugins/<so>, libvfio-user in qdev/lib (make-arm64-package.sh)
RUNPATH    := $$ORIGIN/../lib:$$ORIGIN/..:$$ORIGIN/../../uniq-vgpu/qdev/lib

CORE_HDR   := usc_wire.h usc_virtq.h usc_exec.h
PLUGIN_SRC := uvg-scaler.c usc_wire.c usc_virtq.c usc_exec.c ../uniq-vgpu/pvg-intx.c

.PHONY: all test plugin gates stage stage-check clean
all: test

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/uvg-scaler.so: $(PLUGIN_SRC) $(CORE_HDR) ../uniq-vgpu/pvg-intx.h ../../qdp.h | $(BUILD)
	$(CC) $(CFLAGS) -Wno-unused-parameter -fPIC -shared -fvisibility=hidden -pthread $(QDP_INC) $(VFU_INC) \
	    -o $@ $(PLUGIN_SRC) -L$(VFU_LIBDIR) -lvfio-user -Wl,--enable-new-dtags,-rpath,'$(RUNPATH)' -Wl,--no-undefined

$(BUILD)/test-usc-wire: test_usc_wire.c usc_wire.c usc_wire.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ test_usc_wire.c usc_wire.c

$(BUILD)/test-usc-virtq: test_usc_virtq.c usc_virtq.c usc_virtq.h usc_wire.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ test_usc_virtq.c usc_virtq.c

$(BUILD)/test-usc-exec: test_usc_exec.c usc_exec.c usc_exec.h usc_wire.h | $(BUILD)
	$(CC) $(CFLAGS) -pthread -o $@ test_usc_exec.c usc_exec.c

$(BUILD)/test-uvg-scaler: test_uvg_scaler.c usc_wire.c $(CORE_HDR) ../uniq-vgpu/vfu_mini_client.h $(BUILD)/uvg-scaler.so | $(BUILD)
	$(CC) $(CFLAGS) -Wno-unused-parameter -Wno-missing-field-initializers -pthread $(QDP_INC) $(VFU_INC) -o $@ \
	    test_uvg_scaler.c usc_wire.c -L$(VFU_LIBDIR) -lvfio-user -Wl,-rpath,$(abspath $(VFU_LIBDIR)) -ldl

# design §4.3 (a) at the process boundary: the real qdev-host binary with the plugin (make -C ../.. qdev-host)
QDEV_HOST  ?= ../../qdev-host
$(BUILD)/test-uvg-scaler-host: test_uvg_scaler_host.c usc_exec.h usc_wire.h ../uniq-vgpu/vfu_mini_client.h | $(BUILD)
	$(CC) $(CFLAGS) -Wno-missing-field-initializers -pthread $(VFU_INC) -o $@ test_uvg_scaler_host.c

plugin: $(BUILD)/uvg-scaler.so

test: $(BUILD)/test-usc-wire $(BUILD)/test-usc-virtq $(BUILD)/test-usc-exec $(BUILD)/test-uvg-scaler $(BUILD)/test-uvg-scaler-host
	@rc=0; \
	 echo "== wire decoder + caps encoder (S5 / S4 / S3 / TSV oracle) =="; $(BUILD)/test-usc-wire scaler-caps-0x288-map.tsv || rc=1; \
	 echo "== split virtqueue (VIRTIO 1.x §2.7) =="; $(BUILD)/test-usc-virtq || rc=1; \
	 echo "== executor client, USC1 (socket double) =="; $(BUILD)/test-usc-exec $(SCRATCH) || rc=1; \
	 echo "== the plugin on libvfio-user (real .so, executor double) =="; $(BUILD)/test-uvg-scaler $(BUILD)/uvg-scaler.so $(SCRATCH) || rc=1; \
	 if [ -x $(QDEV_HOST) ]; then \
	   echo "== the plugin in the real qdev-host process (design §4.3 (a)) =="; \
	   $(BUILD)/test-uvg-scaler-host $(abspath $(QDEV_HOST)) $(abspath $(BUILD)/uvg-scaler.so) $(SCRATCH) || rc=1; \
	 else echo "FAIL: no $(QDEV_HOST) binary for the process-boundary test (make -C ../.. qdev-host)"; rc=1; fi; \
	 exit $$rc

# The shipped-object gates (as apple-virgl make-arm64-package.sh applies them to the other plugins).
gates: $(BUILD)/uvg-scaler.so
	@exp=$$($(NM) -D --defined-only $< | awk '{print $$NF}' | sort | tr '\n' ' '); \
	 [ "$$exp" = "qdp_plugin_v1 " ] || { echo "GATE FAIL: defined dynamic exports '$$exp'"; exit 1; }; \
	 echo "GATE PASS: exports exactly qdp_plugin_v1"; \
	 rp=$$($(READELF) -d $< | sed -n 's/.*(RUNPATH).*\[\(.*\)\]/\1/p'); \
	 [ -n "$$rp" ] || { echo "GATE FAIL: no RUNPATH"; exit 1; }; \
	 $(READELF) -d $< | grep -q '(RPATH)' && { echo "GATE FAIL: DT_RPATH present"; exit 1; }; \
	 for e in $${rp//:/ }; do case "$$e" in '$$ORIGIN'*) ;; *) echo "GATE FAIL: RUNPATH entry '$$e'"; exit 1;; esac; done; \
	 echo "GATE PASS: RUNPATH $$rp (\$$ORIGIN-only)"; \
	 abi=$$(sed -n 's/^#define QDP_ABI_VERSION \([0-9]*\)$$/\1/p' ../../qdp.h); \
	 echo "GATE INFO: built against qdp.h QDP_ABI_VERSION $$abi (ops.abi_version = QDP_ABI_VERSION)"; \
	 ws=$$(grep -nE '[[:blank:]]+$$' *.c *.h *.tsv *.md *.sh Makefile); \
	 [ -z "$$ws" ] || { echo "GATE FAIL: trailing whitespace ($$(printf '%s\n' "$$ws" | wc -l) lines, first: $$(printf '%s\n' "$$ws" | head -1 | cut -c1-80))"; exit 1; }; \
	 echo "GATE PASS: no trailing whitespace in the sources and data"

# The package layout (apple-virgl make-arm64-package.sh): qdev/plugins/<so>, the vendored libvfio-user in qdev/lib,
# where the plugin's RUNPATH $$ORIGIN/../lib finds it.
# The staged libvfio-user loses its build-tree RUNPATH (patchelf --remove-rpath, as the recipe does).
STAGE      ?=
SYSROOT    ?= /
LOADER     ?=
PATCHELF   ?= patchelf
stage: $(BUILD)/uvg-scaler.so
	@test -n "$(STAGE)" || { echo "make stage STAGE=<dir>" >&2; exit 1; }
	install -D -m 0755 $(BUILD)/uvg-scaler.so $(STAGE)/qdev/plugins/uvg-scaler.so
	install -D -m 0644 "$$(readlink -f $(VFU_LIBDIR)/libvfio-user.so.0)" $(STAGE)/qdev/lib/libvfio-user.so.0
	$(PATCHELF) --remove-rpath $(STAGE)/qdev/lib/libvfio-user.so.0
stage-check: stage
	READELF=$(READELF) LOADER="$(LOADER)" bash stage-check.sh $(STAGE) $(SYSROOT)

clean:
	rm -rf $(BUILD)
