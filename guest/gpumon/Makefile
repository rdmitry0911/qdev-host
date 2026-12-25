# uniq-vgpu-gpumon.app (pve/uniq-vgpu-gpumon), built on macOS with the Xcode toolchain:
#   make -C guest/gpumon dist   -> build/uniq-vgpu-gpumon.tar.gz (the app, install.sh, the LaunchAgent)
#   make -C guest/gpumon pkg    -> build/uniq-vgpu-gpumon-$(VERSION).pkg (unsigned; sudo installer -pkg ... -target /)
# Build into a fresh OUT; nothing here deletes files.
OUT     ?= build
UARCHS  ?= x86_64 arm64
MINOS   ?= 12.0
VERSION ?= 0.2
NAME    := uniq-vgpu-gpumon
APP     := $(OUT)/$(NAME).app

all: $(APP)/Contents/MacOS/$(NAME)

$(APP)/Contents/MacOS/$(NAME): main.swift Info.plist
	mkdir -p $(APP)/Contents/MacOS
	for a in $(UARCHS); do xcrun swiftc -O -swift-version 5 -target $$a-apple-macos$(MINOS) -o $(OUT)/$(NAME).$$a main.swift \
	    -framework AppKit || exit 1; done
	lipo -create -output $@ $(foreach a,$(UARCHS),$(OUT)/$(NAME).$(a))
	cp Info.plist $(APP)/Contents/Info.plist
	codesign -f -s - $(APP)

dist: all
	COPYFILE_DISABLE=1 tar --no-mac-metadata -czf $(OUT)/$(NAME).tar.gz -C $(OUT) $(NAME).app -C $(CURDIR) install.sh org.uniq-vgpu.gpumon.plist

pkg: all
	mkdir -p $(OUT)/pkgroot/Applications $(OUT)/pkgroot/Library/LaunchAgents $(OUT)/pkgscripts
	ditto $(APP) $(OUT)/pkgroot/Applications/$(NAME).app
	cp org.uniq-vgpu.gpumon.plist $(OUT)/pkgroot/Library/LaunchAgents/
	cp pkg-postinstall.sh $(OUT)/pkgscripts/postinstall && chmod 755 $(OUT)/pkgscripts/postinstall
	pkgbuild --root $(OUT)/pkgroot --scripts $(OUT)/pkgscripts --identifier org.uniq-vgpu.gpumon --version $(VERSION) \
	    --install-location / $(OUT)/$(NAME)-$(VERSION).pkg

.PHONY: all dist pkg
