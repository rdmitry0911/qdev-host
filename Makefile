# qdev-host: out-of-process device host for stock QEMU (vfio-user) with
# org.qemu.Display1-compatible display export. Plugins are shared objects.
#
# libvfio-user: the vendored copy in third_party/libvfio-user carries patches
# the host and v2 plugins need (DMA region fd/offset, thread-safe
# vfu_irq_trigger), so an upstream libvfio-user does not work. By default it is
# built with meson/ninja (needs json-c and cmocka headers) into build/vfu and
# linked with an rpath there ("make vfu" builds only the library). To use a
# copy installed elsewhere, give its prefix in VFU_PREFIX (include/vfio-user,
# lib/libvfio-user.so); PRIVLIB sets a different rpath (packages).
VFU_SRC    := third_party/libvfio-user
VFU_LOCAL  := $(CURDIR)/build/vfu
VFU_PREFIX ?= $(VFU_LOCAL)
VFU_LIBDIR := $(firstword $(wildcard $(VFU_PREFIX)/lib/*-linux-gnu) $(VFU_PREFIX)/lib)
VFU_CFLAGS := -I$(VFU_PREFIX)/include/vfio-user
VFU_LIBS   := -L$(VFU_LIBDIR) -lvfio-user -Wl,-rpath,$(if $(PRIVLIB),$(PRIVLIB),$(VFU_LIBDIR))
ifeq ($(VFU_PREFIX),$(VFU_LOCAL))
VFU_DEP    := $(VFU_LOCAL)/lib/libvfio-user.so.0
endif
# PKG_CONFIG: the target's pkg-config when cross-building (debian/rules passes it)
PKG_CONFIG ?= pkg-config
GLIB_CFLAGS := $(shell $(PKG_CONFIG) --cflags gio-unix-2.0 glib-2.0)
GLIB_LIBS   := $(shell $(PKG_CONFIG) --libs gio-unix-2.0 glib-2.0)
DRM_CFLAGS  := $(shell $(PKG_CONFIG) --cflags libdrm)
DRM_LIBS    := $(shell $(PKG_CONFIG) --libs libdrm)
CFLAGS ?= -O2 -g -Wall -Wno-unused-parameter
PLUGINS := plugins/tb-vga/tb-vga.so plugins/test-v2/test-v2.so plugins/test-v2/test-v2-reload.so

# uniq-vgpu (a GPU on the Apple ParavirtualizedGraphics protocol) links
# QMetal's libmlapi.so and is built only when QMETAL_INCLUDE is given:
#   make QMETAL_INCLUDE=<qmetal>/include QMETAL_LIBDIR=<dir of libmlapi.so>
# QMETAL_RPATH (default QMETAL_LIBDIR) is recorded as the plugin's rpath; with
# QMETAL_RPATH= empty, put libmlapi.so (and its libair2spirv.so.1) on
# LD_LIBRARY_PATH when starting qdev-host instead.
QMETAL_INCLUDE ?=
QMETAL_LIBDIR ?=
QMETAL_RPATH ?= $(QMETAL_LIBDIR)
# pvg-admit.cpp (audit decision 20261219T135556Z finding 1): the scaler listener's root host-work admission behind a
# C-ABI boundary; the one C++ source, compiled by the same driver (by its extension) and linked with libstdc++.
UNIQ_VGPU_SRC := $(addprefix plugins/uniq-vgpu/,uniq-vgpu.c pvg-memory.c pvg-process-vm.c pvg-dmabuf.c pvg-intx.c \
                 pvg-display-size.c pvg-gpu-select.c pvg-scaler.c pvg-admit.cpp)
UNIQ_VGPU_HDR := plugins/uniq-vgpu/pvg.h plugins/uniq-vgpu/pvg-process-vm.h plugins/uniq-vgpu/pvg-intx.h \
                 plugins/uniq-vgpu/pvg-display-size.h plugins/uniq-vgpu/pvg-gpu-select.h plugins/uniq-vgpu/pvg-protocol.h \
                 plugins/uniq-vgpu/pvg_backing.h plugins/uniq-vgpu/pvg_mapper_bridge.h plugins/uniq-vgpu/pvg-scaler.h \
                 plugins/uniq-vgpu/pvg-admit.h $(wildcard plugins/uniq-vgpu/qmu-private/*.h)
GLIB_ONLY_CFLAGS = $(shell $(PKG_CONFIG) --cflags glib-2.0)
GLIB_ONLY_LIBS   = $(shell $(PKG_CONFIG) --libs glib-2.0)
ifneq ($(QMETAL_INCLUDE),)
PLUGINS += plugins/uniq-vgpu/uniq-vgpu.so
endif

# apple-videotoolbox (paravirt VideoToolbox codec device, PCI 1b36:eee2; Apple's is 106b:1a03)
# is the AppleGVA host backend (increment 1). It links libva (VA-API decode)
# and is built only when VIDEOTOOLBOX=1 is given, so the default build is
# unchanged on hosts without libva:
#   make VIDEOTOOLBOX=1
# Its module unit tests (no VM) run with: make apple-videotoolbox-test
VT_DIR := plugins/apple-videotoolbox
VT_SRC := $(addprefix $(VT_DIR)/,apple-videotoolbox.c vtpv_vaapi.c vtpv_nvdec.c vtpv_h264.c \
          vtpv_virtq.c aw_wire.c aw_sbuf.c aw_bplist.c aw_session.c vt_scatter.c vt_land.c vt_submit.c vt_worker.c) \
          plugins/uniq-vgpu/pvg-intx.c
VT_HDR := $(addprefix $(VT_DIR)/,vtpv_proto.h vtpv_vaapi.h vtpv_nvdec.h vtpv_h264.h vtpv_virtq.h \
          aw_wire.h aw_sbuf.h aw_bplist.h aw_session.h vt_scatter.h vt_land.h vt_submit.h vt_worker.h) \
          plugins/uniq-vgpu/pvg_mapper_bridge.h plugins/uniq-vgpu/pvg-intx.h
VT_VA_CFLAGS := $(shell $(PKG_CONFIG) --cflags libva libva-drm 2>/dev/null)
VT_VA_LIBS   := $(shell $(PKG_CONFIG) --libs libva libva-drm 2>/dev/null)
# The stream decode core (vtpv_lavc: libavcodec + VA-API/CUDA hwaccel, keeps the
# DPB across frames) is built in when libavcodec is found; without it the device
# falls back to the legacy intra-only backends. VT_LAVC=0 forces it off.
VT_LAVC_LIBS := $(if $(filter 0,$(VT_LAVC)),,$(shell $(PKG_CONFIG) --libs libavcodec libavutil 2>/dev/null))
ifneq ($(VT_LAVC_LIBS),)
VT_SRC += $(VT_DIR)/vtpv_lavc.c
VT_HDR += $(VT_DIR)/vtpv_lavc.h
VT_VA_CFLAGS += -DVTPV_HAVE_LAVC $(shell $(PKG_CONFIG) --cflags libavcodec libavutil 2>/dev/null)
VT_VA_LIBS += $(VT_LAVC_LIBS)
endif
ifneq ($(VIDEOTOOLBOX),)
PLUGINS += $(VT_DIR)/apple-videotoolbox.so
endif

# uvg-scaler (the paravirt scaler device, PCI 106b:1a0b, that the stock arm64 guest kext AppleM2ScalerParavirtDriver
# binds; apple-virgl lane L156 block B1).  Not in `all` and not in any package: built and tested on its own with
#   make uvg-scaler          (plugins/uvg-scaler/uvg-scaler.so)
#   make uvg-scaler-test     (its native tests: wire, virtqueue, executor client, the plugin on libvfio-user, the
#                             plugin in the real qdev-host process; no VM, no GPU; then the shipped-object gates and
#                             the package-layout gate on plugins/uvg-scaler/build/stage)
USC_DIR := plugins/uvg-scaler
USC_SRC := $(addprefix $(USC_DIR)/,uvg-scaler.c usc_wire.c usc_virtq.c usc_exec.c usc_wire.h usc_virtq.h usc_exec.h) \
           plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-intx.h

all: qdev-host $(PLUGINS) tools/display1-input-bench tools/display1-uiinfo-test tools/vfu-test-client pve/libqdev-vugpu-guard.so tools/qdev-panelctl qdev-disp

vfu: $(VFU_LOCAL)/lib/libvfio-user.so.0

# LD_PRELOAD library for QEMU's vhost-user-gpu (the virgl-gpu plugin's process):
# works around two faults of it (pve/vugpu-guard.c); needs the virglrenderer header.
pve/libqdev-vugpu-guard.so: pve/vugpu-guard.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -fPIC -shared $(GLIB_ONLY_CFLAGS) $(shell $(PKG_CONFIG) --cflags virglrenderer) -o $@ $< $(LDFLAGS) $(GLIB_ONLY_LIBS) -ldl
$(VFU_LOCAL)/lib/libvfio-user.so.0: $(wildcard $(VFU_SRC)/lib/*.[ch] $(VFU_SRC)/include/*.h $(VFU_SRC)/include/*/*.h)
	[ -f build/vfu-build/build.ninja ] || meson setup build/vfu-build $(VFU_SRC) --prefix=$(VFU_LOCAL) --libdir=lib -Dbuildtype=release
	ninja -C build/vfu-build install >/dev/null
	touch $@

# org.qemu.Display1 client and server code from our own interop description of the wire interface
dbus/dbus-display1.c dbus/dbus-display1.h: dbus/qdev-display1.xml
	cd dbus && gdbus-codegen qdev-display1.xml --glib-min-required 2.64 --output-directory . \
	    --interface-prefix org.qemu. --c-namespace QemuDBus --generate-c-code dbus-display1

qdev-host: qdev-host.c cpu-affinity.h qdp-host-async.c qdp-host-async.h qdp-log-format.c qdp-log-format.h qdp-log-frame.h qdp-stderr.h kms-sink.c kms-sink.h panel-owner.c panel-owner.h screen-dump.c screen-dump.h ppm-format.h ui-info-reply.h scanout-flip.h dbus/dbus-display1.c dbus/dbus-display1.h qdp.h display-verb.c display-verb.h panel-modes.h $(VFU_DEP)
	$(CC) $(CFLAGS) -I. $(VFU_CFLAGS) $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ qdev-host.c qdp-host-async.c qdp-log-format.c kms-sink.c panel-owner.c screen-dump.c dbus/dbus-display1.c $(VFU_LIBS) $(GLIB_LIBS) $(DRM_LIBS) -ldl -lpthread

# PANEL-HANDOVER-01: move the --kms panel between instances (qdev-panelctl switch VMID | status); libc only
tools/qdev-panelctl: tools/qdev-panelctl.c panel-owner.c panel-owner.h
	$(CC) $(CFLAGS) -I. -o $@ tools/qdev-panelctl.c panel-owner.c

# L118 U4: the per-connector display process (<vmid>-disp<k>): follow display-owner and the connector's hotplug, lease
# the connector from this VM's gpu0r (U5), attach/detach the guest display port (U6's gpu0r verbs).  disp-follow.c has
# no GLib; U6b-2: the binary runs a GLib main loop for the slot's Display1 receiver (disp-frames.c) and the lessee sink
# (kms-sink.c kms_open_lessee) that scans the slot out on the leased CRTC.
qdev-disp: qdev-disp.c disp-follow.c disp-follow.h disp-frames.c disp-frames.h kms-sink.c kms-sink.h panel-modes.h panel-owner.c \
           panel-owner.h screen-dump.c screen-dump.h dbus/dbus-display1.c dbus/dbus-display1.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ qdev-disp.c disp-follow.c disp-frames.c kms-sink.c panel-owner.c \
	    screen-dump.c dbus/dbus-display1.c $(GLIB_LIBS) $(DRM_LIBS) -lm -pthread
# disp-follow-test: production disp-follow.c against a stand-in gpu0r (a control-socket thread) and DRM probe doubles
tools/disp-follow-test: tools/disp-follow-test.c disp-follow.c disp-follow.h panel-modes.h panel-owner.c panel-owner.h
	$(CC) $(CFLAGS) -I. $(DRM_CFLAGS) -o $@ tools/disp-follow-test.c panel-owner.c $(DRM_LIBS) -lm -pthread
.PHONY: disp-follow-test
disp-follow-test: tools/disp-follow-test
	tools/disp-follow-test
# L118 U6b-2 DISP-SLOT-SCANOUT-01.  kms-lessee-test: the production kms-sink.c opened on a DRM lessee's fd
# (kms_open_lessee) against the cursor test's doubles plus a model of the lessee's view, master and dma-buf syncs;
# disp-frames-test: the production Display1 receiver (disp-frames.c) fed by a fake gpu0r slot export (GDBus p2p on its
# own thread) into that lessee sink.  No DRM device, GPU or guest.
tools/kms-lessee-test: tools/kms-lessee-test.c tools/kms-cursor-test.c kms-sink.c kms-sink.h screen-dump.c screen-dump.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< screen-dump.c $(GLIB_LIBS) $(DRM_LIBS) -pthread -Wl,--wrap=fopen
tools/disp-frames-test: tools/disp-frames-test.c tools/kms-lessee-test.c tools/kms-cursor-test.c disp-frames.c disp-frames.h \
                        kms-sink.c kms-sink.h screen-dump.c screen-dump.h dbus/dbus-display1.c dbus/dbus-display1.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< disp-frames.c dbus/dbus-display1.c screen-dump.c \
	    $(GLIB_LIBS) $(DRM_LIBS) -pthread -Wl,--wrap=fopen -Wl,--wrap=g_dbus_connection_add_filter
.PHONY: kms-lessee-test disp-frames-test
kms-lessee-test: tools/kms-lessee-test
	tools/kms-lessee-test
disp-frames-test: tools/disp-frames-test
	tools/disp-frames-test
	tools/disp-frames-test --stats
# L118 D-U6B-XPROC-TEST: the production qdev-host (a separate process, with the slot test plugin
# plugins/slot-test/slot-test.so) against the production receiver disp-frames.c on the lessee sink of the DRM double;
# R6: also the production qdev-disp.c main (included) as the receiver process, on a disp-follow double
tools/disp-xproc-test: tools/disp-xproc-test.c tools/kms-lessee-test.c tools/kms-cursor-test.c disp-frames.c disp-frames.h \
                       kms-sink.c kms-sink.h screen-dump.c screen-dump.h dbus/dbus-display1.c dbus/dbus-display1.h \
                       qdev-disp.c disp-follow.h panel-owner.c panel-owner.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< disp-frames.c dbus/dbus-display1.c screen-dump.c \
	    panel-owner.c $(GLIB_LIBS) $(DRM_LIBS) -pthread -Wl,--wrap=fopen -Wl,--wrap=g_dbus_connection_emit_signal
.PHONY: disp-xproc-test
disp-xproc-test: qdev-host plugins/slot-test/slot-test.so tools/disp-xproc-test
	timeout 120 tools/disp-xproc-test ./qdev-host plugins/slot-test/slot-test.so

tools/display1-input-bench: tools/display1-input-bench.c
	$(CC) $(CFLAGS) $(GLIB_CFLAGS) -o $@ $< $(GLIB_LIBS)

# Display1 SetUIInfo reply of qdev-host (ui-info-reply.h): unit cases without
# arguments ("make ui-info-reply-test"), a live call against a running
# qdev-host with ADDRESS W H EXPECT (tools/test-abi-v2.sh).
tools/display1-uiinfo-test: tools/display1-uiinfo-test.c ui-info-reply.h qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -I. $(VFU_CFLAGS) $(GLIB_CFLAGS) -o $@ $< $(GLIB_LIBS)

ui-info-reply-test: tools/display1-uiinfo-test
	tools/display1-uiinfo-test

# IDLE-PATH-1a: how a new plugin scanout is taken (scanout-flip.h): SAME / FLIP / MODE and the slot map cache, unit cases only
tools/scanout-flip-test: tools/scanout-flip-test.c scanout-flip.h qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -I. $(VFU_CFLAGS) -o $@ $<

scanout-flip-test: tools/scanout-flip-test
	tools/scanout-flip-test

# Native cases of the guest cursor on a --kms monitor (KMS-CURSOR): the production kms-sink.c compiled into the test
# with doubles for the DRM calls (no DRM device, no GPU, no VM): "make kms-cursor-test".
tools/kms-cursor-test: tools/kms-cursor-test.c kms-sink.c kms-sink.h screen-dump.c screen-dump.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< screen-dump.c $(GLIB_LIBS) $(DRM_LIBS) -pthread -Wl,--wrap=fopen

# L177 D1-RECV-STATS: the receiver sink's behaviour-neutral flip and cursor-ioctl counters (kms_recv_stats), the
# production kms-sink.c on the cursor test's doubles
tools/kms-recv-stats-test: tools/kms-recv-stats-test.c tools/kms-cursor-test.c kms-sink.c kms-sink.h screen-dump.c screen-dump.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< screen-dump.c $(GLIB_LIBS) $(DRM_LIBS) -pthread -Wl,--wrap=fopen

tools/kms-preferred-fallback-test: tools/kms-preferred-fallback-test.c tools/kms-cursor-test.c kms-sink.c kms-sink.h screen-dump.c screen-dump.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< screen-dump.c $(GLIB_LIBS) $(DRM_LIBS) -pthread -Wl,--wrap=fopen

# KMS-ZC-SCALE: a guest mode the connector has no mode for, zero-copy and scaled to fit by the primary plane (atomic);
# the production kms-sink.c against the cursor test's doubles plus a model of the kernel's atomic/plane side.
tools/kms-zc-scale-test: tools/kms-zc-scale-test.c tools/kms-cursor-test.c kms-sink.c kms-sink.h screen-dump.c screen-dump.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< screen-dump.c $(GLIB_LIBS) $(DRM_LIBS) -lm -pthread -Wl,--wrap=fopen

# L165 CPU-AFFINITY: the device process's CPU set at startup (cpu-affinity.h cpu_affinity_plan, as qdev-host.c
# setup_cpu_affinity applies it) on sysfs fixture trees (X2 Elite, x86 symmetric / multi-L3 / hybrid Intel, big.LITTLE)
tools/cpu-affinity-test: tools/cpu-affinity-test.c cpu-affinity.h
	$(CC) $(CFLAGS) -I. -o $@ $<
.PHONY: cpu-affinity-test
cpu-affinity-test: tools/cpu-affinity-test
	tools/cpu-affinity-test

# L130 PANEL-MODES-01: a DRM connector's guest list (panel-modes.h: the --kms panel's probe and disp-follow), on
# synthetic connector records; no DRM device
tools/panel-modes-test: tools/panel-modes-test.c panel-modes.h
	$(CC) $(CFLAGS) -I. $(DRM_CFLAGS) -o $@ $< -lm
.PHONY: panel-modes-test
panel-modes-test: tools/panel-modes-test
	tools/panel-modes-test

# PANEL-HANDOVER-01: one --kms panel shared by several instances, moved by qdev-panelctl.  kms-panel-test: two sinks on one
# device with a DRM-master model (production kms-sink.c, the cursor test's doubles); panel-owner-test: the display-owner
# file and the control-socket primitives (panel-owner.c); panel-handover-test: production qdev-host.c instances in forked
# processes with real control sockets, moved by the qdev-panelctl binary.  "make panel-tests" runs all three.
tools/kms-panel-test: tools/kms-panel-test.c tools/kms-cursor-test.c kms-sink.c kms-sink.h screen-dump.c screen-dump.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< screen-dump.c $(GLIB_LIBS) $(DRM_LIBS) -pthread -Wl,--wrap=fopen
tools/panel-owner-test: tools/panel-owner-test.c panel-owner.c panel-owner.h
	$(CC) $(CFLAGS) -I. -o $@ $< panel-owner.c -pthread -Wl,--wrap=rename
.PHONY: kms-panel-test panel-owner-test panel-handover-test panel-tests
kms-panel-test: tools/kms-panel-test
	tools/kms-panel-test
panel-owner-test: tools/panel-owner-test
	tools/panel-owner-test
panel-handover-test: $(VFU_DEP) dbus/dbus-display1.h
	VFU_PREFIX=$(VFU_PREFIX) tools/run-panel-handover-test.sh
# L118 U6a: gpu0r's "display <k> attach|detach" verb (production ctl_command + display-verb.c) before a qdp v5 double
.PHONY: display-verb-test
display-verb-test: $(VFU_DEP) dbus/dbus-display1.h
	VFU_PREFIX=$(VFU_PREFIX) tools/run-display-verb-test.sh
# L118 U6b-1: each guest display slot's frames on its own Display1 p2p socket (production qdev-host.c display core and
# servers before a qdp v5 plugin double; a GDBus Display1 client in a forked process)
.PHONY: display1-slot-test
display1-slot-test: $(VFU_DEP) dbus/dbus-display1.h
	VFU_PREFIX=$(VFU_PREFIX) tools/run-display1-slot-test.sh
# L178 OUTPUT-ON-DEMAND: port 0's picture only while a viewer, the panel or a dump takes it (production qdev-host.c before
# a qdp v7 plugin double, the Display1 client above and the DRM doubles)
.PHONY: output-on-demand-test
output-on-demand-test: $(VFU_DEP) dbus/dbus-display1.h
	VFU_PREFIX=$(VFU_PREFIX) tools/run-output-on-demand-test.sh
panel-tests: kms-panel-test panel-owner-test panel-handover-test

# D-W6-NATIVE-TEST-EXIT1: the W6 host-logger native suite (tests/w6-host-logger).  Every test links the production
# qdp-host-async.c and qdp-log-format.c, with the --wrap set its file defines (__wrap_X); only the exit-handover and
# logf-domain tests enable the logger's test seams.  The production test runs a qdev-host linked with w6_host_start_probe.c's observers.
# Binaries go to $(OUTPUT_DIR)/w6 when OUTPUT_DIR is set (concurrent runs), else build/w6.
W6_DIR := tests/w6-host-logger
W6_OUT ?= $(if $(OUTPUT_DIR),$(OUTPUT_DIR)/w6,build/w6)
W6_TESTS := w6_format_domain_test w6_frame_codec_native_test w6_host_async_input_test w6_host_async_native_test \
            w6_host_async_oversize_test w6_host_async_provenance_test w6_host_async_submit_test w6_host_bootstrap_test \
            w6_host_drain_test w6_host_exit_handover_test w6_host_preworker_test w6_host_summary_test \
            w6_host_logf_domain_test
W6_LOGGER := qdp-host-async.c qdp-host-async.h qdp-log-format.c qdp-log-format.h qdp-log-frame.h qdp-stderr.h
$(W6_OUT)/w6_format_domain_test: W6_FLAGS := -Wl,--wrap=strnlen
$(W6_OUT)/w6_host_bootstrap_test: W6_FLAGS := -Wl,--wrap=pthread_create
$(W6_OUT)/w6_host_preworker_test: W6_FLAGS := -Wl,--wrap=snprintf,--wrap=memcpy,--wrap=clock_gettime,--wrap=write
$(W6_OUT)/w6_host_exit_handover_test: W6_FLAGS := -DQDP_HOST_ASYNC_TEST_HOOKS
$(W6_OUT)/w6_host_logf_domain_test: W6_FLAGS := -DQDP_HOST_ASYNC_TEST_HOOKS
$(W6_OUT)/%: $(W6_DIR)/%.c $(W6_DIR)/w6_host_async_native_test.c $(W6_DIR)/w6_host_async_test_api.h $(W6_LOGGER)
	@mkdir -p $(W6_OUT)
	$(CC) -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -pthread -I. $(W6_FLAGS) -o $@ $< qdp-host-async.c qdp-log-format.c
$(W6_OUT)/qdev-host-w6probe: qdev-host $(W6_DIR)/w6_host_start_probe.c
	@mkdir -p $(W6_OUT)
	$(CC) $(CFLAGS) -I. $(VFU_CFLAGS) $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ qdev-host.c qdp-host-async.c qdp-log-format.c kms-sink.c panel-owner.c screen-dump.c dbus/dbus-display1.c $(W6_DIR)/w6_host_start_probe.c $(VFU_LIBS) $(GLIB_LIBS) $(DRM_LIBS) -ldl -lpthread \
	  -Wl,--wrap=qdp_host_async_bootstrap_v1,--wrap=qdp_host_async_activate_v1,--wrap=qdp_host_async_submit_v1,--wrap=qdp_host_async_drain_v1,--wrap=qdp_host_async_preworker_flush_v1
$(W6_OUT)/w6_host_production_test: $(W6_DIR)/w6_host_production_test.c
	@mkdir -p $(W6_OUT)
	$(CC) -std=gnu11 -O1 -g -Wall -pthread -o $@ $< -ldl
# D9 R3: the admission-wait owner test - a qdev-host linked with w6_host_admit_probe.c's submit observer, test-v2's
# IRQ thread on the real host_irq_trigger no-eventfd path
$(W6_OUT)/qdev-host-admitprobe: qdev-host $(W6_DIR)/w6_host_admit_probe.c
	@mkdir -p $(W6_OUT)
	$(CC) $(CFLAGS) -I. $(VFU_CFLAGS) $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ qdev-host.c qdp-host-async.c qdp-log-format.c kms-sink.c panel-owner.c screen-dump.c dbus/dbus-display1.c $(W6_DIR)/w6_host_admit_probe.c $(VFU_LIBS) $(GLIB_LIBS) $(DRM_LIBS) -ldl -lpthread \
	  -Wl,--wrap=qdp_host_async_submit_v1
$(W6_OUT)/w6_host_owner_admission_test: $(W6_DIR)/w6_host_owner_admission_test.c plugins/uniq-vgpu/vfu_mini_client.h
	@mkdir -p $(W6_OUT)
	$(CC) -std=gnu11 -O1 -g -Wall -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ $<
.PHONY: w6-tests
w6-tests: $(addprefix $(W6_OUT)/,$(W6_TESTS) w6_host_production_test qdev-host-w6probe w6_host_owner_admission_test qdev-host-admitprobe) plugins/test-v2/test-v2.so
	@echo "== executables (sha256)"; sha256sum $(addprefix $(W6_OUT)/,$(W6_TESTS) w6_host_production_test qdev-host-w6probe w6_host_owner_admission_test qdev-host-admitprobe) plugins/test-v2/test-v2.so; \
	fail=0; for t in $(W6_TESTS); do echo "== $$t"; timeout 120 $(W6_OUT)/$$t || { echo "FAILED $$t"; fail=$$((fail + 1)); }; done; \
	echo "== w6_host_production_test"; \
	timeout 120 $(W6_OUT)/w6_host_production_test $(W6_OUT)/qdev-host-w6probe plugins/test-v2/test-v2.so || { echo "FAILED w6_host_production_test"; fail=$$((fail + 1)); }; \
	echo "== w6_host_owner_admission_test"; \
	timeout 60 $(W6_OUT)/w6_host_owner_admission_test $(W6_OUT)/qdev-host-admitprobe plugins/test-v2/test-v2.so || { echo "FAILED w6_host_owner_admission_test"; fail=$$((fail + 1)); }; \
	echo "w6-tests: $$fail failed suite(s)"; [ $$fail -eq 0 ]

.PHONY: kms-cursor-test kms-recv-stats-test kms-preferred-fallback-test kms-zc-scale-test kms-zc-scale-host-test kms-cursor-e01 kms-dump-test screen-dump-test control-dump-test intx-resamplefd-test vfu-log-diag-test vfu-erom-test vfu-caphdr-test
kms-cursor-test: tools/kms-cursor-test
	tools/kms-cursor-test
kms-recv-stats-test: tools/kms-recv-stats-test
	tools/kms-recv-stats-test
kms-preferred-fallback-test: tools/kms-preferred-fallback-test
	tools/kms-preferred-fallback-test
kms-zc-scale-test: tools/kms-zc-scale-test
	tools/kms-zc-scale-test
# the production qdev-host.c display dispatch in front of kms-sink.c and the model above, a retain-two producer double
kms-zc-scale-host-test: $(VFU_DEP) dbus/dbus-display1.h
	VFU_PREFIX=$(VFU_PREFIX) tools/run-kms-zc-scale-host-test.sh
kms-dump-test: tools/kms-cursor-test
	tools/kms-cursor-test --dump

tools/screen-dump-test: tools/screen-dump-test.c screen-dump.c screen-dump.h ppm-format.h
	$(CC) $(CFLAGS) -I. -o $@ $< screen-dump.c -pthread -Wl,--wrap=fopen

screen-dump-test: tools/screen-dump-test
	tools/screen-dump-test

tools/control-dump-hold.so: tools/control-dump-hold.c
	$(CC) $(CFLAGS) -fPIC -shared -o $@ $< -ldl

tools/control-dump-test: tools/control-dump-test.c tools/control-dump-hold.so
	$(CC) $(CFLAGS) -o $@ $<

control-dump-test: qdev-host plugins/test-v2/test-v2.so tools/control-dump-test
	tools/control-dump-test control
	tools/control-dump-test signal

# D-VFU-INTX-RESAMPLEFD: the real qdev-host + test-v2 keep and watch a KVM client's INTx resamplefd (set, replace,
# clear, INTx disable, lost client).  No VM, KVM or GPU.
tools/intx-resamplefd-test: tools/intx-resamplefd-test.c plugins/uniq-vgpu/vfu_mini_client.h $(VFU_DEP)
	$(CC) $(CFLAGS) -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ $<

intx-resamplefd-test: qdev-host plugins/test-v2/test-v2.so tools/intx-resamplefd-test
	tools/intx-resamplefd-test

# L93 diagnostics (INTx stall candidate (c)): libvfio-user's errors routed into the qdev-host log, rate-limited, and
# the stats printed at the exit-on-disconnect exit.  The real qdev-host + test-v2; no VM, KVM or GPU.
tools/vfu-log-diag-test: tools/vfu-log-diag-test.c plugins/uniq-vgpu/vfu_mini_client.h $(VFU_DEP)
	$(CC) $(CFLAGS) -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ $<

vfu-log-diag-test: qdev-host plugins/test-v2/test-v2.so plugins/test-v2/test-v2-reload.so tools/vfu-log-diag-test
	tools/vfu-log-diag-test

# D-VFU-EROM-WRITE: config writes to the Expansion ROM BAR (0x30) follow the PCI rule (no ROM: read-only zero; a ROM:
# size-masked address + enable), are never refused and log nothing.  The real qdev-host + test-v2; no VM, KVM or GPU.
tools/vfu-erom-test: tools/vfu-erom-test.c plugins/uniq-vgpu/vfu_mini_client.h $(VFU_DEP)
	$(CC) $(CFLAGS) -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ $<

vfu-erom-test: qdev-host plugins/test-v2/test-v2.so tools/vfu-erom-test
	tools/vfu-erom-test

# D-VFU-CAPHDR-EPERM: config writes that touch a capability header (ID / Next, the vendor-specific length, an extended
# header) are accepted without effect and without an error, as Linux vfio-pci drops them; the body bytes of the same
# access are handled as if written alone.  The real qdev-host + test-v2 (caps=all for every header size); no VM.
tools/vfu-caphdr-test: tools/vfu-caphdr-test.c plugins/uniq-vgpu/vfu_mini_client.h $(VFU_DEP)
	$(CC) $(CFLAGS) -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ $<

vfu-caphdr-test: qdev-host plugins/test-v2/test-v2.so tools/vfu-caphdr-test
	tools/vfu-caphdr-test

# Every event sequence up to length 3 x one injected refusal, with the invariants after each step (E-01).
kms-cursor-e01: tools/kms-cursor-test
	tools/kms-cursor-test --e01

# QEMU's Display1 Audio over its p2p dbus display through QMP (no guest; stock QEMU, dbus-daemon, python3-gi):
# make qemu-audio-p2p-test QEMU=/path/qemu-system-x86_64 QEMU_L=/path/pc-bios
qemu-audio-p2p-test: qdev-host plugins/tb-vga/tb-vga.so
	QEMU=$(QEMU) QEMU_L=$(QEMU_L) tools/test-qemu-audio-p2p.sh

# test client for plugins without a VM: speaks vfio-user itself, needs only the protocol header
tools/vfu-test-client: tools/vfu-test-client.c $(VFU_DEP)
	$(CC) $(CFLAGS) $(VFU_CFLAGS) -o $@ $< -lpthread

plugins/%.so: plugins/%.c qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -fPIC -shared -I. $(VFU_CFLAGS) -o $@ $< $(VFU_LIBS) -lpthread

# ABI 4 variant of test-v2 (counting reload) for tools/test-reload-guard.sh
plugins/test-v2/test-v2-reload.so: plugins/test-v2/test-v2.c qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -fPIC -shared -I. $(VFU_CFLAGS) -DTEST_V2_RELOAD -o $@ $< $(VFU_LIBS) -lpthread

# $(1): extra compiler flags (the test-only variant's -DUNIQ_VGPU_TEST_HOOKS)
define uniq_vgpu_link
	@test -n "$(QMETAL_INCLUDE)" -a -n "$(QMETAL_LIBDIR)" || \
	    { echo "uniq-vgpu needs QMETAL_INCLUDE and QMETAL_LIBDIR" >&2; exit 1; }
	$(CC) $(CFLAGS) $(1) -fPIC -shared -pthread -fvisibility=hidden -I. -Iplugins/uniq-vgpu \
	    -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) $(GLIB_ONLY_CFLAGS) -o $@ $(UNIQ_VGPU_SRC) \
	    $(VFU_LIBS) -L$(QMETAL_LIBDIR) -Wl,--no-as-needed -lmlapi -Wl,--as-needed \
	    $(if $(QMETAL_RPATH),-Wl$(comma)-rpath$(comma)$(QMETAL_RPATH)) \
	    $(GLIB_ONLY_LIBS) -ldl -lm -lstdc++
endef
plugins/uniq-vgpu/uniq-vgpu.so: $(UNIQ_VGPU_SRC) $(UNIQ_VGPU_HDR) qdp.h $(VFU_DEP)
	$(call uniq_vgpu_link,)

# L124 D-UV-TEST-HOOKS-IN-PROD: the test-only plugin - the same sources with the selftest's hooks (uniq_vgpu_test_*,
# -DUNIQ_VGPU_TEST_HOOKS).  Never in PLUGINS or a package: run selftest --display-ports against it.
plugins/uniq-vgpu/uniq-vgpu-test.so: $(UNIQ_VGPU_SRC) $(UNIQ_VGPU_HDR) qdp.h $(VFU_DEP)
	$(call uniq_vgpu_link,-DUNIQ_VGPU_TEST_HOOKS)

# Native check of both plugins' ELF dynamic exports (pvg_export_test.c EXP-01..05): the production .so exports only
# qdp_plugin_v1 (qdp.h QDP_PLUGIN_SYMBOL), the test .so only adds the hooks.  No dlopen: no libmlapi, Vulkan or GPU.
plugins/uniq-vgpu/pvg_export_test: plugins/uniq-vgpu/pvg_export_test.c
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: uniq-vgpu-export-test
uniq-vgpu-export-test: plugins/uniq-vgpu/uniq-vgpu.so plugins/uniq-vgpu/uniq-vgpu-test.so plugins/uniq-vgpu/pvg_export_test
	plugins/uniq-vgpu/pvg_export_test plugins/uniq-vgpu/uniq-vgpu.so plugins/uniq-vgpu/uniq-vgpu-test.so

# Warm-swap VARIABLE backings (increment 2): tiny backend-identity .so's the
# plugin dlopen-swaps under a live guest (quiesce -> swap -> resume). The frozen
# envelope (PVG MMIO/FIFO contract) is untouched. See pvg_backing.h.
plugins/uniq-vgpu/backing_A.so: plugins/uniq-vgpu/backing_A.c plugins/uniq-vgpu/pvg_backing.h
	$(CC) $(CFLAGS) -fPIC -shared -Iplugins/uniq-vgpu -o $@ $<
plugins/uniq-vgpu/backing_B.so: plugins/uniq-vgpu/backing_B.c plugins/uniq-vgpu/pvg_backing.h
	$(CC) $(CFLAGS) -fPIC -shared -Iplugins/uniq-vgpu -o $@ $<
.PHONY: pvg-backings
pvg-backings: plugins/uniq-vgpu/backing_A.so plugins/uniq-vgpu/backing_B.so

# Selftest fixture (step 10f, --reload-unloadable): a SONAME'd .so whose dlopen
# fails with "undefined symbol" (no -z defs, so the link leaves it unresolved).
plugins/uniq-vgpu/stub_unloadable.so: plugins/uniq-vgpu/stub_unloadable.c
	$(CC) $(CFLAGS) -fPIC -shared -Wl,-soname,libmlapi.so -o $@ $<

# Self-test of the uniq-vgpu plugin on a vfu context without a VM (see
# plugins/uniq-vgpu/README.md). Runs the real libmlapi; select the Vulkan
# driver with VK_ICD_FILENAMES (e.g. lavapipe) when no GPU should be used.
plugins/uniq-vgpu/selftest: plugins/uniq-vgpu/selftest.c plugins/uniq-vgpu/vfu_mini_client.h qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -pthread -rdynamic -I. -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) -o $@ $< \
	    $(VFU_LIBS) -ldl

uniq-vgpu-selftest: plugins/uniq-vgpu/uniq-vgpu.so plugins/uniq-vgpu/selftest
	plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so
	UVG_DISP_D1_DEST=1 plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so
	plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so --personality 0xeee1
	plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so --arm64-route
	plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so --display-ppi 72
	plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so --panel-modes

# Native unit test of the process-VM provider and the ordinary physical capture
# (production pvg-process-vm.c / pvg-memory.c / pvg-dmabuf.c; no VM, GPU or
# libmlapi; QMetal headers only): descriptor ownership per mapped range
# (PVM-RANGE-NOHANDLE-01), data identity, pin across the client's unregister.  The test binary alone links with
# -Wl,--wrap=ioctl (PVM-CAPTURE-HOSTPTR-01: a UDMABUF_CREATE_LIST item list above 1 MiB fails with ENOMEM, the
# kernel's order-9 list copy on a fragmented host); no production object is built with it.
PVM_TEST_SRC := $(addprefix plugins/uniq-vgpu/,pvg_process_vm_test.c pvg-process-vm.c pvg-memory.c pvg-dmabuf.c)
plugins/uniq-vgpu/pvg_process_vm_test: $(PVM_TEST_SRC) $(UNIQ_VGPU_HDR) qdp.h $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "pvg_process_vm_test needs QMETAL_INCLUDE" >&2; exit 1; }
	$(CC) $(CFLAGS) -pthread -I. -Iplugins/uniq-vgpu -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) $(GLIB_ONLY_CFLAGS) \
	    -o $@ $(PVM_TEST_SRC) $(GLIB_ONLY_LIBS) -Wl,--wrap=ioctl

uniq-vgpu-pvm-test: plugins/uniq-vgpu/pvg_process_vm_test
	plugins/uniq-vgpu/pvg_process_vm_test

# PVM-CAPTURE-SIZE-01 (D-L33-HOST-UDMABUF-SIZE): host qualification for guest Shared buffers up to the guest
# maxBufferLength (1 GiB) through the production capture export; prints the host's udmabuf limits.
uniq-vgpu-capture-size-test: plugins/uniq-vgpu/pvg_process_vm_test
	plugins/uniq-vgpu/pvg_process_vm_test capture-size

# Native test of the uniq-vgpu interrupt line (D-ARM64-INTX): production pvg-intx.c (level INTx state, irq=
# msi|intx|auto dispatch) over the vendored libvfio-user, driven by a vfio-user client in the same process
# (config space, SET_IRQS, assert/deassert by eventfd counts).  No VM, GPU or libmlapi.
plugins/uniq-vgpu/pvg_intx_test: plugins/uniq-vgpu/pvg_intx_test.c plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-intx.h plugins/uniq-vgpu/vfu_mini_client.h $(VFU_DEP)
	$(CC) $(CFLAGS) -pthread -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ plugins/uniq-vgpu/pvg_intx_test.c \
	    plugins/uniq-vgpu/pvg-intx.c $(VFU_LIBS)

# Storm/loss model of the arm64 F5 shared level INTx (D-ARM64-WAKE-WS-HANG B''): production pvg-intx.c driven by
# labelled doubles of the XNU shared interrupt controller, AppleARMGIC, the KVM level SPI + resampler and QMetal
# (see the file's header for their scope).  No libvfio-user link (its four entry points are stubbed), VM or GPU.
plugins/uniq-vgpu/pvg_intx_xnu_model_test: plugins/uniq-vgpu/pvg_intx_xnu_model_test.c plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-intx.h $(VFU_DEP)
	$(CC) $(CFLAGS) -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ plugins/uniq-vgpu/pvg_intx_xnu_model_test.c \
	    plugins/uniq-vgpu/pvg-intx.c

uniq-vgpu-intx-test: plugins/uniq-vgpu/pvg_intx_test plugins/uniq-vgpu/pvg_intx_xnu_model_test
	plugins/uniq-vgpu/pvg_intx_test
	plugins/uniq-vgpu/pvg_intx_xnu_model_test

# Native test of the display description (D-ARM64-DISPLAY-PHYSICAL-SIZE): production pvg-display-size.c
# (display-ppi, the configured list a new Session gets, the size of a UI request).  No VM, GPU or
# libmlapi; QMetal headers only.
plugins/uniq-vgpu/pvg_display_size_test: plugins/uniq-vgpu/pvg_display_size_test.c plugins/uniq-vgpu/pvg-display-size.c plugins/uniq-vgpu/pvg-display-size.h qdp.h $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "pvg_display_size_test needs QMETAL_INCLUDE" >&2; exit 1; }
	$(CC) $(CFLAGS) -I. -Iplugins/uniq-vgpu -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) -o $@ \
	    plugins/uniq-vgpu/pvg_display_size_test.c plugins/uniq-vgpu/pvg-display-size.c -lm

uniq-vgpu-display-size-test: plugins/uniq-vgpu/pvg_display_size_test
	plugins/uniq-vgpu/pvg_display_size_test
# Native test of the plugin's GPU selector (B13-G1-GPU-SELECT-01): production pvg-gpu-select.c
plugins/uniq-vgpu/pvg_gpu_select_test: plugins/uniq-vgpu/pvg_gpu_select_test.c plugins/uniq-vgpu/pvg-gpu-select.c plugins/uniq-vgpu/pvg-gpu-select.h plugins/uniq-vgpu/qmu-private/qmu_physical_gpu_v1.h
	@test -n "$(QMETAL_INCLUDE)" || { echo "pvg_gpu_select_test needs QMETAL_INCLUDE" >&2; exit 1; }
	$(CC) -std=gnu11 -O1 -g -Wall -Wextra -pthread -Iplugins/uniq-vgpu -I$(QMETAL_INCLUDE) -o $@ plugins/uniq-vgpu/pvg_gpu_select_test.c plugins/uniq-vgpu/pvg-gpu-select.c $(GLIB_ONLY_CFLAGS) $(GLIB_ONLY_LIBS)
uniq-vgpu-gpu-select-test: plugins/uniq-vgpu/pvg_gpu_select_test
	plugins/uniq-vgpu/pvg_gpu_select_test

# L130 PANEL-MODES-01: production primary-display list from the --kms panel (display_attach(0), ui_info, reload)
# with a capturing QMetal boundary double; no VM or GPU.
.PHONY: uniq-vgpu-panel-modes-test
uniq-vgpu-panel-modes-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-panel-modes-test needs QMETAL_INCLUDE" >&2; exit 1; }
	QMETAL_INCLUDE="$(QMETAL_INCLUDE)" VFU_PREFIX="$(VFU_PREFIX)" bash plugins/uniq-vgpu/run_panel_modes_test.sh

# Production slot attach/replacement/replay with a capturing QMetal boundary double; no VM or GPU.
.PHONY: uniq-vgpu-slot-origin-test
uniq-vgpu-slot-origin-test:
	QMETAL_INCLUDE="$(QMETAL_INCLUDE)" VFU_PREFIX="$(VFU_PREFIX)" bash tools/run-pvg-slot-origin-test.sh

# L118 U6b-1 (DISP-SLOT-EXPORT-01): production uniq-vgpu.c as the per-port display client of QMetal and the producer of
# each slot's scanout, before QMetal and host doubles.  QMETAL_INCLUDE: a QMetal include with the per-port callbacks.
.PHONY: uniq-vgpu-slot-export-test
uniq-vgpu-slot-export-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-slot-export-test needs QMETAL_INCLUDE" >&2; exit 1; }
	QMETAL_SOURCE=$(QMETAL_INCLUDE)/.. VFU_PREFIX=$(VFU_PREFIX) plugins/uniq-vgpu/run_slot_export_test.sh
# L178 OUTPUT-ON-DEMAND: production uniq-vgpu.c as the maker of port 0's picture, told by the host whether anybody takes
# it (qdp v7 output_wanted), before QMetal and host doubles.
.PHONY: uniq-vgpu-output-wanted-test
uniq-vgpu-output-wanted-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-output-wanted-test needs QMETAL_INCLUDE" >&2; exit 1; }
	QMETAL_SOURCE=$(QMETAL_INCLUDE)/.. VFU_PREFIX=$(VFU_PREFIX) plugins/uniq-vgpu/run_output_wanted_test.sh
# D-PLUGIN-LOG-WARN-ADMIT: production uniq-vgpu.c's device log queue under a burst (WARN/ERROR admitted past the limit,
# to a hard bound, a drop past it reported), before a host log double.  No VM or GPU; QMetal headers only.
.PHONY: uniq-vgpu-log-admission-test
uniq-vgpu-log-admission-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-log-admission-test needs QMETAL_INCLUDE" >&2; exit 1; }
	QMETAL_INCLUDE=$(QMETAL_INCLUDE) VFU_PREFIX=$(VFU_PREFIX) bash plugins/uniq-vgpu/run_log_admission_test.sh
# D-QMU-LOG-DUAL-SINK-MACROS: production uniq-vgpu.c declares QMetal's shared log destination (an optional export)
# only when its bridge lines reach the ML fallback's stream (log=stderr on fd 2).  No VM, GPU or libmlapi.
.PHONY: uniq-vgpu-log-shared-sink-test
uniq-vgpu-log-shared-sink-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-log-shared-sink-test needs QMETAL_INCLUDE" >&2; exit 1; }
	QMETAL_INCLUDE=$(QMETAL_INCLUDE) VFU_PREFIX=$(VFU_PREFIX) bash plugins/uniq-vgpu/run_log_shared_sink_test.sh
# D-VM103-COMPLETION-LOG-RATE: production uniq-vgpu.c's per-frame display-completion line under the hot-path rate rule
# (first AGFX_LOG_INITIAL_COUNT, then every AGFX_LOG_INTERVAL-th), the completion queue unchanged.  No VM or GPU.
.PHONY: uniq-vgpu-completion-log-rate-test
uniq-vgpu-completion-log-rate-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-completion-log-rate-test needs QMETAL_INCLUDE" >&2; exit 1; }
	QMETAL_INCLUDE=$(QMETAL_INCLUDE) VFU_PREFIX=$(VFU_PREFIX) bash plugins/uniq-vgpu/run_completion_log_rate_test.sh

# L153 U1-A (QMetal QMU-GUEST-PERSONALITY-01): production uniq-vgpu.c declares the eee1 guest personality at Session
# creation (realize and reload) only for device-id=0xeee1, before stand-in libmlapi objects bound by the production
# binder.  No VM, GPU or libmlapi.  QMETAL_INCLUDE: a QMetal include with qmu_guest_personality (main 4a7520464+).
.PHONY: uniq-vgpu-personality-test
uniq-vgpu-personality-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-personality-test needs QMETAL_INCLUDE" >&2; exit 1; }
	QMETAL_INCLUDE=$(QMETAL_INCLUDE) VFU_PREFIX=$(VFU_PREFIX) bash plugins/uniq-vgpu/run_personality_test.sh

# D-MIRROR-PANEL-FREEZE B2 (lane L158): the scaler executor listener (scaler-sock=, production pvg-scaler.c) and the
# production uniq-vgpu.c's arg, binder, open/close and dispatch hunks, against a stub executor and stand-in libmlapi
# objects bound by the production binder.  No VM, GPU or libmlapi; QMetal headers only.
.PHONY: uniq-vgpu-scaler-test
uniq-vgpu-scaler-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-scaler-test needs QMETAL_INCLUDE" >&2; exit 1; }
	QMETAL_INCLUDE=$(QMETAL_INCLUDE) VFU_PREFIX=$(VFU_PREFIX) bash plugins/uniq-vgpu/run_scaler_test.sh

# D-QDEV-RESET-FAILED-REARM (lane L165): pvg_reset after a failed QMetal device reset (refused to the caller, the
# firmware identity not re-armed, guest MMIO refused) on the production uniq-vgpu.c, with libmlapi doubles and a real
# libvfio-user context.  No VM, GPU, Session or libmlapi; QMetal headers only.
.PHONY: uniq-vgpu-reset-rearm-test
uniq-vgpu-reset-rearm-test: $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "uniq-vgpu-reset-rearm-test needs QMETAL_INCLUDE" >&2; exit 1; }
	mkdir -p build/uniq-vgpu-reset-rearm-test
	QMETAL_INCLUDE=$(QMETAL_INCLUDE) VFU_PREFIX=$(VFU_PREFIX) OUTPUT_DIR=$(CURDIR)/build/uniq-vgpu-reset-rearm-test \
	    bash plugins/uniq-vgpu/run_reset_rearm_test.sh

# Native test of the configured binary-version ceiling (apple-virgl L50 piece 6, ARM64-PVG-CEILING-01): production
# pvg-protocol.h.  No VM, GPU, libmlapi or QMetal headers.
plugins/uniq-vgpu/pvg_protocol_test: plugins/uniq-vgpu/pvg_protocol_test.c plugins/uniq-vgpu/pvg-protocol.h
	$(CC) $(CFLAGS) -Iplugins/uniq-vgpu -o $@ plugins/uniq-vgpu/pvg_protocol_test.c

uniq-vgpu-protocol-test: plugins/uniq-vgpu/pvg_protocol_test
	plugins/uniq-vgpu/pvg_protocol_test

# apple-videotoolbox: the multi-source codec device + libva backend. Explicit
# rule (overrides the generic plugins/%.so single-source rule).
$(VT_DIR)/apple-videotoolbox.so: $(VT_SRC) $(VT_HDR) qdp.h $(VFU_DEP)
	@test -n "$(VT_VA_LIBS)" || { echo "apple-videotoolbox needs libva (pkg-config libva libva-drm)" >&2; exit 1; }
	$(CC) $(CFLAGS) -fPIC -shared -I. -I$(VT_DIR) $(VFU_CFLAGS) $(VT_VA_CFLAGS) \
	    -o $@ $(VT_SRC) $(VFU_LIBS) $(VT_VA_LIBS) -lpthread -ldl

# Module unit tests without a VM (protocol handler always; VA-API backend live
# on a render node, skipped if none; plugin ABI smoke).
.PHONY: apple-videotoolbox-test
apple-videotoolbox-test:
	$(MAKE) -C $(VT_DIR) test

# uvg-scaler: explicit rule (overrides the generic plugins/%.so single-source rule); the plugin's own Makefile
# builds it (exports qdp_plugin_v1 only, RUNPATH $$ORIGIN-only) and `make -C $(USC_DIR) gates` checks that.
.PHONY: uvg-scaler uvg-scaler-test
$(USC_DIR)/uvg-scaler.so: $(USC_SRC) qdp.h $(VFU_DEP)
	$(MAKE) -C $(USC_DIR) VFU_LIBDIR=$(VFU_LIBDIR) plugin
	cp $(USC_DIR)/build/uvg-scaler.so $@
uvg-scaler: $(USC_DIR)/uvg-scaler.so
uvg-scaler-test: qdev-host $(VFU_DEP)
	$(MAKE) -C $(USC_DIR) VFU_LIBDIR=$(VFU_LIBDIR) test gates stage-check STAGE=$(CURDIR)/$(USC_DIR)/build/stage

install: all
	install -D -m 755 qdev-host $(DESTDIR)$(PREFIX)/bin/qdev-host
	install -D -m 755 tools/qdev-panelctl $(DESTDIR)$(PREFIX)/bin/qdev-panelctl
	install -D -m 755 qdev-disp $(DESTDIR)$(PREFIX)/bin/qdev-disp
	install -D -m 644 qdp.h $(DESTDIR)$(PREFIX)/include/qdev-host/qdp.h
	install -D -m 755 plugins/tb-vga/tb-vga.so $(DESTDIR)$(PREFIX)/lib/qdev-host/tb-vga.so
	install -D -m 644 plugins/tb-vga/edid-1280x800.bin $(DESTDIR)$(PREFIX)/share/qdev-host/edid-1280x800.bin

clean:
	rm -f qdev-host plugins/*/*.so pve/libqdev-vugpu-guard.so plugins/uniq-vgpu/selftest plugins/uniq-vgpu/pvg_process_vm_test plugins/uniq-vgpu/pvg_intx_test plugins/uniq-vgpu/pvg_intx_xnu_model_test plugins/uniq-vgpu/pvg_display_size_test plugins/uniq-vgpu/pvg_protocol_test tools/display1-input-bench tools/display1-uiinfo-test tools/vfu-test-client dbus/dbus-display1.c dbus/dbus-display1.h
	rm -f tools/screen-dump-test tools/control-dump-test tools/control-dump-hold.so tools/vfu-log-diag-test tools/vfu-erom-test tools/vfu-caphdr-test
	rm -f tools/qdev-panelctl tools/kms-panel-test tools/panel-owner-test qdev-disp tools/disp-follow-test
	rm -f tools/kms-recv-stats-test tools/kms-lessee-test tools/disp-frames-test tools/disp-xproc-test plugins/slot-test/slot-test.so tools/cpu-affinity-test
	rm -rf $(VT_DIR)/build $(USC_DIR)/build

distclean: clean
	rm -rf build

PREFIX ?= /usr/local
comma := ,
.PHONY: all clean distclean install vfu uniq-vgpu-scaler-test uniq-vgpu-gpu-select-test uniq-vgpu-selftest uniq-vgpu-pvm-test uniq-vgpu-capture-size-test uniq-vgpu-intx-test uniq-vgpu-display-size-test uniq-vgpu-protocol-test ui-info-reply-test qemu-audio-p2p-test
