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
UNIQ_VGPU_SRC := $(addprefix plugins/uniq-vgpu/,uniq-vgpu.c pvg-memory.c pvg-process-vm.c pvg-dmabuf.c pvg-intx.c \
                 pvg-display-size.c)
UNIQ_VGPU_HDR := plugins/uniq-vgpu/pvg.h plugins/uniq-vgpu/pvg-process-vm.h plugins/uniq-vgpu/pvg-intx.h \
                 plugins/uniq-vgpu/pvg-display-size.h \
                 plugins/uniq-vgpu/pvg_backing.h plugins/uniq-vgpu/pvg_mapper_bridge.h \
                 $(wildcard plugins/uniq-vgpu/qmu-private/*.h)
GLIB_ONLY_CFLAGS = $(shell $(PKG_CONFIG) --cflags glib-2.0)
GLIB_ONLY_LIBS   = $(shell $(PKG_CONFIG) --libs glib-2.0)
# UD-1 H-A: uniq-vgpu.so is the frozen SHIM qdev-host loads (uvg-shim.c: no QMetal, no libmlapi); the device is the
# reloadable CORE uniq-vgpu-core.so (the former plugin sources + uvg-record.c), loaded by the shim from core=PATH or
# from next to it.  Both are built when QMETAL_INCLUDE is given.
UVG_SHIM_SRC := plugins/uniq-vgpu/uvg-shim.c plugins/uniq-vgpu/uvg-record.c plugins/uniq-vgpu/uvg-elf.c
UVG_SHIM_HDR := plugins/uniq-vgpu/uvg-core.h plugins/uniq-vgpu/uvg-record.h plugins/uniq-vgpu/uvg-elf.h qdp.h
UVG_CORE_SRC := $(UNIQ_VGPU_SRC) plugins/uniq-vgpu/uvg-record.c plugins/uniq-vgpu/uvg-elf.c
UVG_CORE_HDR := $(UNIQ_VGPU_HDR) plugins/uniq-vgpu/uvg-core.h plugins/uniq-vgpu/uvg-record.h plugins/uniq-vgpu/uvg-elf.h
ifneq ($(QMETAL_INCLUDE),)
PLUGINS += plugins/uniq-vgpu/uniq-vgpu.so plugins/uniq-vgpu/uniq-vgpu-core.so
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

all: qdev-host $(PLUGINS) tools/display1-input-bench tools/display1-uiinfo-test tools/vfu-test-client pve/libqdev-vugpu-guard.so

vfu: $(VFU_LOCAL)/lib/libvfio-user.so.0

# LD_PRELOAD library for QEMU's vhost-user-gpu (the virgl-gpu plugin's process):
# works around two faults of it (pve/vugpu-guard.c); needs the virglrenderer header.
pve/libqdev-vugpu-guard.so: pve/vugpu-guard.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -fPIC -shared $(GLIB_ONLY_CFLAGS) $(shell $(PKG_CONFIG) --cflags virglrenderer) -o $@ $< $(LDFLAGS) $(GLIB_ONLY_LIBS) -ldl
$(VFU_LOCAL)/lib/libvfio-user.so.0: $(wildcard $(VFU_SRC)/lib/*.[ch] $(VFU_SRC)/include/*.h $(VFU_SRC)/include/*/*.h)
	[ -f build/vfu-build/build.ninja ] || meson setup build/vfu-build $(VFU_SRC) --prefix=$(VFU_LOCAL) --libdir=lib -Dbuildtype=release
	ninja -C build/vfu-build install >/dev/null
	touch $@

dbus/dbus-display1.c dbus/dbus-display1.h: dbus/dbus-display1.xml
	cd dbus && gdbus-codegen dbus-display1.xml --glib-min-required 2.64 --output-directory . \
	    --interface-prefix org.qemu. --c-namespace QemuDBus --generate-c-code dbus-display1

qdev-host: qdev-host.c kms-sink.c kms-sink.h kms-bind.c kms-bind.h ui-info-reply.h scanout-flip.h dbus/dbus-display1.c dbus/dbus-display1.h qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -I. $(VFU_CFLAGS) $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ qdev-host.c kms-sink.c kms-bind.c dbus/dbus-display1.c $(VFU_LIBS) $(GLIB_LIBS) $(DRM_LIBS) -ldl -lpthread -lm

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
tools/kms-cursor-test: tools/kms-cursor-test.c kms-sink.c kms-sink.h
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< $(GLIB_LIBS) $(DRM_LIBS)

.PHONY: kms-cursor-test kms-cursor-e01
kms-cursor-test: tools/kms-cursor-test
	tools/kms-cursor-test

# Every event sequence up to length 3 x one injected refusal, with the invariants after each step (E-01).
kms-cursor-e01: tools/kms-cursor-test
	tools/kms-cursor-test --e01

# Native cases of binding a monitor to a running device and unbinding it (UD-2 D1, QH-KMS-01..13): the production
# kms-sink.c and kms-bind.c with a DRM card double and a fixture sysfs tree (no DRM device, GPU or VM): "make kms-attach-test".
tools/kms-attach-test: tools/kms-attach-test.c kms-bind.c kms-bind.h kms-sink.c kms-sink.h tests/pve/alias_reply_driver.py tests/pve/control_terminal_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< $(GLIB_LIBS) $(DRM_LIBS) -lm

.PHONY: kms-attach-test
kms-attach-test: tools/kms-attach-test
	tools/kms-attach-test

# The real qdev-host scanout state and KMS feed, with only the mapping boundary doubled.
tools/kms-feed-test: tools/kms-feed-test.c qdev-host.c kms-bind.h scanout-flip.h qdp.h dbus/dbus-display1.h
	$(CC) $(CFLAGS) -Wno-unused-function -ffunction-sections -fdata-sections -I. $(VFU_CFLAGS) $(GLIB_CFLAGS) $(DRM_CFLAGS) -Wl,--gc-sections -o $@ $< $(GLIB_LIBS) $(DRM_LIBS) -ldl -lpthread -lm
.PHONY: kms-feed-test
kms-feed-test: tools/kms-feed-test
	tools/kms-feed-test

# Exercise actual qdev-host startup exits with scoped binding, loader and VFU doubles; no DRM device is opened.
tools/kms-startup-test: tools/kms-startup-test.c qdev-host.c kms-sink.c kms-bind.c kms-bind.h dbus/dbus-display1.c dbus/dbus-display1.h qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -Wno-unused-function -I. $(VFU_CFLAGS) $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< kms-sink.c kms-bind.c dbus/dbus-display1.c $(VFU_LIBS) $(GLIB_LIBS) $(DRM_LIBS) -ldl -lpthread -lm
.PHONY: kms-startup-test
kms-startup-test: tools/kms-startup-test
	tools/kms-startup-test

# Native assertions around the real PVE move routine and scoped device-control doubles.
tools/pve-legacy-move-test: tools/pve-legacy-move-test.c tests/pve/legacy_move_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-legacy-move-test
pve-legacy-move-test: tools/pve-legacy-move-test
	tools/pve-legacy-move-test

# Native socket peer for the production PVE control client's reply framing.
tools/pve-control-frame-test: tools/pve-control-frame-test.c tests/pve/control_frame_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-control-frame-test
pve-control-frame-test: tools/pve-control-frame-test
	tools/pve-control-frame-test

# Native assertions for the production PVE KMS status parser.
tools/pve-status-schema-test: tools/pve-status-schema-test.c tests/pve/status_schema_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-status-schema-test
pve-status-schema-test: tools/pve-status-schema-test
	tools/pve-status-schema-test

# Native assertions for complete PVE KMS mutation terminals.
tools/pve-control-terminal-test: tools/pve-control-terminal-test.c tests/pve/control_terminal_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-control-terminal-test
pve-control-terminal-test: tools/pve-control-terminal-test
	tools/pve-control-terminal-test

# Native assertions for operation-correlated PVE control with a scoped Unix peer.
tools/pve-op-control-test: tools/pve-op-control-test.c tests/pve/op_control_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-op-control-test
pve-op-control-test: tools/pve-op-control-test
	tools/pve-op-control-test

# Production PVE control plus production KMS binding, with DRM/sysfs doubles.
tools/pve-kms-op-integration-test: tools/pve-kms-op-integration-test.c tools/kms-attach-test.c tests/pve/op_integration_driver.py kms-bind.c kms-sink.c pve/qdev_pve.py
	$(CC) $(CFLAGS) -Wno-unused-function -I. $(GLIB_CFLAGS) $(DRM_CFLAGS) -o $@ $< $(GLIB_LIBS) $(DRM_LIBS) -lm
.PHONY: pve-kms-op-integration-test
pve-kms-op-integration-test: tools/pve-kms-op-integration-test
	tools/pve-kms-op-integration-test

# Native assertions for truthful move-rollback outcome reporting.
tools/pve-rollback-outcome-test: tools/pve-rollback-outcome-test.c tests/pve/rollback_outcome_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-rollback-outcome-test
pve-rollback-outcome-test: tools/pve-rollback-outcome-test
	tools/pve-rollback-outcome-test

# Native assertions for contextual move-persistence failure reporting.
tools/pve-persist-outcome-test: tools/pve-persist-outcome-test.c tests/pve/persist_outcome_driver.py tests/pve/single_persist_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-persist-outcome-test
pve-persist-outcome-test: tools/pve-persist-outcome-test
	tools/pve-persist-outcome-test

# Native assertions for concurrently scheduled production PVE configuration writers.
tools/pve-config-lock-test: tools/pve-config-lock-test.c tests/pve/config_lock_driver.py tests/pve/config_move_lock_driver.py tests/pve/config_lock_trace.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-config-lock-test
pve-config-lock-test: tools/pve-config-lock-test
	tools/pve-config-lock-test

# Native assertions for source identity in detach consumers.
tools/pve-detach-identity-test: tools/pve-detach-identity-test.c tests/pve/detach_identity_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-detach-identity-test
pve-detach-identity-test: tools/pve-detach-identity-test
	tools/pve-detach-identity-test

# Native assertions for options in lost-reply reconciliation.
tools/pve-reconcile-options-test: tools/pve-reconcile-options-test.c tests/pve/reconcile_options_driver.py pve/qdev_pve.py
	$(CC) $(CFLAGS) -o $@ $<
.PHONY: pve-reconcile-options-test
pve-reconcile-options-test: tools/pve-reconcile-options-test
	tools/pve-reconcile-options-test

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

# ABI 5 variant without quiesce/resume (shim_core_test S5c: --quiesced is refused, never reported as done)
plugins/test-v2/test-v5-noquiesce.so: plugins/test-v2/test-v2.c qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -fPIC -shared -I. $(VFU_CFLAGS) -DTEST_V5_NOQUIESCE -o $@ $< $(VFU_LIBS) -lpthread

# the libmlapi double whose suspend state carries the display list (exports qmu_display_attach; shim_core_test S6e)
plugins/uniq-vgpu/test-mlapi-w7k/libmlapi.so: plugins/uniq-vgpu/mlapi_double.c plugins/uniq-vgpu/mlapi_double_throw.cpp
	@mkdir -p plugins/uniq-vgpu/test-mlapi-w7k
	$(CC) $(CFLAGS) -DDOUBLE_W7K -fPIC -fvisibility=hidden -Iplugins/uniq-vgpu -I$(QMETAL_INCLUDE) -c -o $@.c.o $<
	$(CXX) $(CFLAGS) -fPIC -fvisibility=hidden -c -o $@.cpp.o plugins/uniq-vgpu/mlapi_double_throw.cpp
	$(CXX) -shared -Wl,-soname,libmlapi.so -o $@ $@.c.o $@.cpp.o
	rm -f $@.c.o $@.cpp.o

# the shim's test build (one-shot allocation faults under UVG_TEST_FAULT_DIR; never shipped)
plugins/uniq-vgpu/test-stubs/uniq-vgpu-shim-faults.so: $(UVG_SHIM_SRC) $(UVG_SHIM_HDR) $(VFU_DEP)
	@mkdir -p plugins/uniq-vgpu/test-stubs
	$(CC) $(CFLAGS) -DUVG_SHIM_TEST_FAULTS -fPIC -shared -pthread -fvisibility=hidden -I. -Iplugins/uniq-vgpu $(VFU_CFLAGS) \
	    -o $@ $(UVG_SHIM_SRC) -ldl

# the shim: frozen after VM103's last-reboot package; libvfio-user only for its types (it calls none)
plugins/uniq-vgpu/uniq-vgpu.so: $(UVG_SHIM_SRC) $(UVG_SHIM_HDR) $(VFU_DEP)
	$(CC) $(CFLAGS) -fPIC -shared -pthread -fvisibility=hidden -I. -Iplugins/uniq-vgpu $(VFU_CFLAGS) \
	    -o $@ $(UVG_SHIM_SRC) -ldl

# the core: a SONAME (the shim stamps a unique one into each co-resident copy), no static TLS, no NODELETE
plugins/uniq-vgpu/uniq-vgpu-core.so: $(UVG_CORE_SRC) $(UVG_CORE_HDR) qdp.h $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" -a -n "$(QMETAL_LIBDIR)" || \
	    { echo "uniq-vgpu-core needs QMETAL_INCLUDE and QMETAL_LIBDIR" >&2; exit 1; }
	$(CC) $(CFLAGS) $(UVG_CORE_CFLAGS) -fPIC -shared -pthread -fvisibility=hidden -I. -Iplugins/uniq-vgpu \
	    -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) $(GLIB_ONLY_CFLAGS) -Wl,-soname,uniq-vgpu-core.so -o $@ $(UVG_CORE_SRC) \
	    $(VFU_LIBS) -L$(QMETAL_LIBDIR) -Wl,--no-as-needed -lmlapi -Wl,--as-needed \
	    $(if $(QMETAL_RPATH),-Wl$(comma)-rpath$(comma)$(QMETAL_RPATH)) \
	    $(GLIB_ONLY_LIBS) -ldl

# TEST ONLY (T-HA-OUT): the same core writing one more, optional, record tag (0x7e)
plugins/uniq-vgpu/test-stubs/uniq-vgpu-core-extra.so: $(UVG_CORE_SRC) $(UVG_CORE_HDR) qdp.h $(VFU_DEP)
	@mkdir -p plugins/uniq-vgpu/test-stubs
	$(CC) $(CFLAGS) -DUVG_CORE_TEST_EXTRA_TAG -fPIC -shared -pthread -fvisibility=hidden -I. -Iplugins/uniq-vgpu \
	    -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) $(GLIB_ONLY_CFLAGS) -Wl,-soname,uniq-vgpu-core.so -o $@ $(UVG_CORE_SRC) \
	    $(VFU_LIBS) -L$(QMETAL_LIBDIR) -Wl,--no-as-needed -lmlapi -Wl,--as-needed \
	    $(if $(QMETAL_RPATH),-Wl$(comma)-rpath$(comma)$(QMETAL_RPATH)) $(GLIB_ONLY_LIBS) -ldl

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
plugins/uniq-vgpu/selftest: plugins/uniq-vgpu/selftest.c qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -pthread -rdynamic -I. -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) -o $@ $< \
	    $(VFU_LIBS) -ldl

uniq-vgpu-selftest: plugins/uniq-vgpu/uniq-vgpu.so plugins/uniq-vgpu/uniq-vgpu-core.so plugins/uniq-vgpu/selftest
	plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so
	UVG_DISP_D1_DEST=1 plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so
	plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so --personality 0xeee1
	plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so --display-ppi 72

# ---------------------------------------------------------------- UD-1 H-A: shim / reloadable core (W6a)
# Tier-1 native tests (no GPU, no VM, no QMetal): the qdev-host binary + the shim uniq-vgpu.so driven by an in-test
# vfio-user client, with stub cores (stub_core.c variants) and, for T-HA-OUT, the production core over a libmlapi
# double (mlapi_double.c).  "make uniq-vgpu-shim-test QMETAL_INCLUDE=... QMETAL_LIBDIR=...".
UVG_TDIR := plugins/uniq-vgpu/test-stubs
UVG_STUB_VARIANTS := A B badmajor small nosym env statictls failcreate busy extraopt extramu resident nodelete noop \
                     exportlost exportdown nullpriv
UVG_STUBS := $(foreach v,$(UVG_STUB_VARIANTS),$(UVG_TDIR)/stub_$(v).so)
STUB_FLAGS_A          := -DSTUB_ID='"A"'
STUB_FLAGS_B          := -DSTUB_ID='"B"'
STUB_FLAGS_badmajor   := -DSTUB_ID='"badmajor"' -DSTUB_ABI_MAJOR=2
STUB_FLAGS_small      := -DSTUB_ID='"small"' -DSTUB_SMALL_OPS
STUB_FLAGS_nosym      := -DSTUB_ID='"nosym"' -DSTUB_NO_SYMBOL
STUB_FLAGS_env        := -DSTUB_ID='"env"' -DSTUB_ENVELOPE='"pvg-envelope-2"'
STUB_FLAGS_statictls  := -DSTUB_ID='"statictls"' -DSTUB_STATIC_TLS -ftls-model=initial-exec
STUB_FLAGS_failcreate := -DSTUB_ID='"failcreate"' -DSTUB_FAIL_CREATE
STUB_FLAGS_busy       := -DSTUB_ID='"busy"' -DSTUB_EXPORT_BUSY
STUB_FLAGS_extraopt   := -DSTUB_ID='"extraopt"' -DSTUB_EXTRA_OPT
STUB_FLAGS_extramu    := -DSTUB_ID='"extramu"' -DSTUB_EXTRA_MU
STUB_FLAGS_resident   := -DSTUB_ID='"resident"' -DSTUB_RESIDENT
STUB_FLAGS_nodelete   := -DSTUB_ID='"nodelete"' -Wl,-z,nodelete
STUB_FLAGS_noop       := -DSTUB_ID='"noop"' -DSTUB_NO_OP
STUB_FLAGS_exportlost := -DSTUB_ID='"exportlost"' -DSTUB_EXPORT_LOST
STUB_FLAGS_exportdown := -DSTUB_ID='"exportdown"' -DSTUB_EXPORT_DOWN
STUB_FLAGS_nullpriv   := -DSTUB_ID='"nullpriv"' -DSTUB_NULL_PRIV
UVG_STUB_SRC := plugins/uniq-vgpu/stub_core.c plugins/uniq-vgpu/uvg-record.c plugins/uniq-vgpu/pvg-intx.c
UVG_STUB_HDR := plugins/uniq-vgpu/uvg-core.h plugins/uniq-vgpu/uvg-record.h plugins/uniq-vgpu/stub_core_shm.h \
                plugins/uniq-vgpu/pvg-intx.h qdp.h
$(UVG_TDIR)/stub_%.so: $(UVG_STUB_SRC) $(UVG_STUB_HDR) $(VFU_DEP)
	@mkdir -p $(UVG_TDIR)
	$(CC) $(CFLAGS) -fPIC -shared -pthread -fvisibility=hidden -I. -Iplugins/uniq-vgpu $(VFU_CFLAGS) $(STUB_FLAGS_$*) \
	    -Wl,-soname,uniq-vgpu-stub-core.so -o $@ $(UVG_STUB_SRC) $(VFU_LIBS)

# the libmlapi double (SONAME libmlapi.so, found through LD_LIBRARY_PATH by the production core under test)
plugins/uniq-vgpu/test-mlapi/libmlapi.so: plugins/uniq-vgpu/mlapi_double.c plugins/uniq-vgpu/mlapi_double_throw.cpp
	@test -n "$(QMETAL_INCLUDE)" || { echo "the libmlapi double needs QMETAL_INCLUDE" >&2; exit 1; }
	@mkdir -p plugins/uniq-vgpu/test-mlapi
	$(CC) $(CFLAGS) -fPIC -fvisibility=hidden -Iplugins/uniq-vgpu -I$(QMETAL_INCLUDE) -c -o $@.c.o $<
	$(CXX) $(CFLAGS) -fPIC -fvisibility=hidden -c -o $@.cpp.o plugins/uniq-vgpu/mlapi_double_throw.cpp
	$(CXX) -shared -Wl,-soname,libmlapi.so -o $@ $@.c.o $@.cpp.o
	rm -f $@.c.o $@.cpp.o

plugins/uniq-vgpu/shim_core_test: plugins/uniq-vgpu/shim_core_test.c plugins/uniq-vgpu/uvg-record.c \
                                  plugins/uniq-vgpu/uvg-record.h plugins/uniq-vgpu/stub_core_shm.h \
                                  plugins/uniq-vgpu/vfu_mini_client.h qdp.h $(VFU_DEP)
	$(CC) $(CFLAGS) -pthread -I. -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ plugins/uniq-vgpu/shim_core_test.c \
	    plugins/uniq-vgpu/uvg-record.c

UVG_SHIM_TEST_DEPS := qdev-host plugins/uniq-vgpu/uniq-vgpu.so $(UVG_STUBS) plugins/uniq-vgpu/shim_core_test \
                      plugins/test-v2/test-v5-noquiesce.so plugins/uniq-vgpu/test-stubs/uniq-vgpu-shim-faults.so \
                      plugins/uniq-vgpu/backing_A.so
UVG_SHIM_TEST_REAL := $(wildcard plugins/uniq-vgpu/uvg-shim.c)
ifneq ($(UVG_SHIM_TEST_REAL),)
UVG_SHIM_TEST_DEPS += plugins/uniq-vgpu/uniq-vgpu-core.so $(UVG_TDIR)/uniq-vgpu-core-extra.so \
                      plugins/uniq-vgpu/test-mlapi/libmlapi.so plugins/uniq-vgpu/test-mlapi-w7k/libmlapi.so
UVG_SHIM_TEST_ARGS = plugins/uniq-vgpu/uniq-vgpu-core.so $(UVG_TDIR)/uniq-vgpu-core-extra.so plugins/uniq-vgpu/test-mlapi
endif
.PHONY: uniq-vgpu-shim-test uvg-stubs
uvg-stubs: $(UVG_STUBS)
uniq-vgpu-shim-test: $(UVG_SHIM_TEST_DEPS)
	timeout 600 plugins/uniq-vgpu/shim_core_test ./qdev-host plugins/uniq-vgpu/uniq-vgpu.so $(UVG_TDIR) $(UVG_SHIM_TEST_ARGS)

# Native unit test of the process-VM provider and the ordinary physical capture
# (production pvg-process-vm.c / pvg-memory.c / pvg-dmabuf.c; no VM, GPU or
# libmlapi; QMetal headers only): descriptor ownership per mapped range
# (PVM-RANGE-NOHANDLE-01), data identity, pin across the client's unregister.
PVM_TEST_SRC := $(addprefix plugins/uniq-vgpu/,pvg_process_vm_test.c pvg-process-vm.c pvg-memory.c pvg-dmabuf.c)
plugins/uniq-vgpu/pvg_process_vm_test: $(PVM_TEST_SRC) $(UNIQ_VGPU_HDR) qdp.h $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "pvg_process_vm_test needs QMETAL_INCLUDE" >&2; exit 1; }
	$(CC) $(CFLAGS) -pthread -I. -Iplugins/uniq-vgpu -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) $(GLIB_ONLY_CFLAGS) \
	    -o $@ $(PVM_TEST_SRC) $(GLIB_ONLY_LIBS)

uniq-vgpu-pvm-test: plugins/uniq-vgpu/pvg_process_vm_test
	plugins/uniq-vgpu/pvg_process_vm_test

# Native test of the uniq-vgpu interrupt line (D-ARM64-INTX): production pvg-intx.c (level INTx state, irq=
# msi|intx|auto dispatch) over the vendored libvfio-user, driven by a vfio-user client in the same process
# (config space, SET_IRQS, assert/deassert by eventfd counts).  No VM, GPU or libmlapi.
plugins/uniq-vgpu/pvg_intx_test: plugins/uniq-vgpu/pvg_intx_test.c plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-intx.h plugins/uniq-vgpu/vfu_mini_client.h $(VFU_DEP)
	$(CC) $(CFLAGS) -pthread -Iplugins/uniq-vgpu $(VFU_CFLAGS) -o $@ plugins/uniq-vgpu/pvg_intx_test.c \
	    plugins/uniq-vgpu/pvg-intx.c $(VFU_LIBS)

uniq-vgpu-intx-test: plugins/uniq-vgpu/pvg_intx_test
	plugins/uniq-vgpu/pvg_intx_test

# Native test of the display description (D-ARM64-DISPLAY-PHYSICAL-SIZE): production pvg-display-size.c
# (display-ppi, the configured list a new Session gets, the size of a UI request).  No VM, GPU or
# libmlapi; QMetal headers only.
plugins/uniq-vgpu/pvg_display_size_test: plugins/uniq-vgpu/pvg_display_size_test.c plugins/uniq-vgpu/pvg-display-size.c plugins/uniq-vgpu/pvg-display-size.h qdp.h $(VFU_DEP)
	@test -n "$(QMETAL_INCLUDE)" || { echo "pvg_display_size_test needs QMETAL_INCLUDE" >&2; exit 1; }
	$(CC) $(CFLAGS) -I. -Iplugins/uniq-vgpu -I$(QMETAL_INCLUDE) $(VFU_CFLAGS) -o $@ \
	    plugins/uniq-vgpu/pvg_display_size_test.c plugins/uniq-vgpu/pvg-display-size.c -lm

uniq-vgpu-display-size-test: plugins/uniq-vgpu/pvg_display_size_test
	plugins/uniq-vgpu/pvg_display_size_test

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

install: all
	install -D -m 755 qdev-host $(DESTDIR)$(PREFIX)/bin/qdev-host
	install -D -m 644 qdp.h $(DESTDIR)$(PREFIX)/include/qdev-host/qdp.h
	install -D -m 755 plugins/tb-vga/tb-vga.so $(DESTDIR)$(PREFIX)/lib/qdev-host/tb-vga.so
	install -D -m 644 plugins/tb-vga/edid-1280x800.bin $(DESTDIR)$(PREFIX)/share/qdev-host/edid-1280x800.bin

clean:
	rm -f qdev-host plugins/*/*.so pve/libqdev-vugpu-guard.so plugins/uniq-vgpu/selftest plugins/uniq-vgpu/pvg_process_vm_test plugins/uniq-vgpu/pvg_intx_test plugins/uniq-vgpu/pvg_display_size_test tools/display1-input-bench tools/display1-uiinfo-test tools/vfu-test-client dbus/dbus-display1.c dbus/dbus-display1.h
	rm -rf $(VT_DIR)/build plugins/uniq-vgpu/test-stubs plugins/uniq-vgpu/test-mlapi plugins/uniq-vgpu/test-mlapi-w7k
	rm -f plugins/uniq-vgpu/shim_core_test

distclean: clean
	rm -rf build

PREFIX ?= /usr/local
comma := ,
.PHONY: all clean distclean install vfu uniq-vgpu-selftest uniq-vgpu-pvm-test uniq-vgpu-intx-test uniq-vgpu-display-size-test ui-info-reply-test qemu-audio-p2p-test
