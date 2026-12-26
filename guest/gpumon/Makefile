# uniq-vgpu-gpumon.app (pve/uniq-vgpu-gpumon), built on macOS with the Xcode toolchain:
#   make -C guest/gpumon dist   -> build/uniq-vgpu-gpumon.tar.gz (the app with uniq-vgpu-gpumond inside, install.sh, the
#                                  LaunchAgent and the LaunchDaemon)
#   make -C guest/gpumon test   -> builds and runs test/main.swift (menu.swift on real NSMenu objects, GPUMON-MENU-01) and
#                                  test/broker/main.swift (broker.swift + port.swift on a pty, GPUMON-BROKER-01)
#   make -C guest/gpumon pkg    -> build/uniq-vgpu-gpumon-$(VERSION).pkg (unsigned; sudo installer -pkg ... -target /)
# Build into a fresh OUT; nothing here deletes files.
OUT     ?= build
UARCHS  ?= x86_64 arm64
MINOS   ?= 12.0
VERSION ?= 0.4
NAME    := uniq-vgpu-gpumon
DAEMON  := uniq-vgpu-gpumond
APP     := $(OUT)/$(NAME).app

all: $(APP)/Contents/MacOS/$(NAME)

# the app and the broker daemon in one bundle, one ad-hoc signature over both
$(APP)/Contents/MacOS/$(NAME): main.swift menu.swift port.swift broker.swift gpumond/main.swift Info.plist
	mkdir -p $(APP)/Contents/MacOS $(OUT)/d
	for a in $(UARCHS); do xcrun swiftc -O -swift-version 5 -target $$a-apple-macos$(MINOS) -o $(OUT)/$(NAME).$$a main.swift menu.swift \
	    port.swift -framework AppKit || exit 1; done
	for a in $(UARCHS); do xcrun swiftc -O -swift-version 5 -target $$a-apple-macos$(MINOS) -o $(OUT)/d/$(DAEMON).$$a \
	    gpumond/main.swift broker.swift port.swift || exit 1; done
	lipo -create -output $(APP)/Contents/MacOS/$(DAEMON) $(foreach a,$(UARCHS),$(OUT)/d/$(DAEMON).$(a))
	lipo -create -output $@ $(foreach a,$(UARCHS),$(OUT)/$(NAME).$(a))
	cp Info.plist $(APP)/Contents/Info.plist
	codesign -f -s - $(APP)/Contents/MacOS/$(DAEMON)
	codesign -f -s - $(APP)

# native tests: menu.swift on real NSMenu objects (no window server needed), contract GPUMON-MENU-01; broker.swift and
# port.swift against a pty standing in for the port, contract GPUMON-BROKER-01
test: menu.swift test/main.swift broker.swift port.swift test/broker/main.swift
	mkdir -p $(OUT)
	xcrun swiftc -swift-version 5 -target $$(uname -m)-apple-macos$(MINOS) -o $(OUT)/menu-test menu.swift test/main.swift \
	    -framework AppKit
	$(OUT)/menu-test
	xcrun swiftc -swift-version 5 -target $$(uname -m)-apple-macos$(MINOS) -o $(OUT)/broker-test broker.swift port.swift \
	    test/broker/main.swift
	$(OUT)/broker-test

dist: all
	COPYFILE_DISABLE=1 tar --no-mac-metadata -czf $(OUT)/$(NAME).tar.gz -C $(OUT) $(NAME).app -C $(CURDIR) install.sh org.uniq-vgpu.gpumon.plist \
	    org.uniq-vgpu.gpumond.plist

pkg: all
	mkdir -p $(OUT)/pkgroot/Applications $(OUT)/pkgroot/Library/LaunchAgents $(OUT)/pkgroot/Library/LaunchDaemons $(OUT)/pkgscripts
	ditto $(APP) $(OUT)/pkgroot/Applications/$(NAME).app
	cp org.uniq-vgpu.gpumon.plist $(OUT)/pkgroot/Library/LaunchAgents/
	cp org.uniq-vgpu.gpumond.plist $(OUT)/pkgroot/Library/LaunchDaemons/
	cp pkg-postinstall.sh $(OUT)/pkgscripts/postinstall && chmod 755 $(OUT)/pkgscripts/postinstall
	pkgbuild --root $(OUT)/pkgroot --scripts $(OUT)/pkgscripts --identifier org.uniq-vgpu.gpumon --version $(VERSION) \
	    --install-location / $(OUT)/$(NAME)-$(VERSION).pkg

.PHONY: all test dist pkg
