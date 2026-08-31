# scanhippo — firmware and app in one repo.
#
#   make check     everything that can be verified without hardware
#   make debug     run the app on an attached device, tethered to this Mac
#   make install   put a standalone release build on the phone, then unplug

SHELL := /bin/bash
APP   := src/app
HOST  := src/test/host

.PHONY: help check firmware analyze test debug release install apk icon clean

help:  ## Show this help
	@grep -hE '^[a-z-]+:.*?## ' $(MAKEFILE_LIST) | \
	  awk -F':.*?## ' '{printf "  \033[1m%-10s\033[0m %s\n", $$1, $$2}'

check: firmware analyze test  ## Everything verifiable without a board or a phone

firmware:  ## Host test suites for the sketches — no board, no Arduino toolchain
	@$(MAKE) -C $(HOST) check

analyze:  ## Static analysis of the app
	@cd $(APP) && flutter analyze

test:  ## App unit tests
	@cd $(APP) && flutter test

debug:  ## Run the app on the attached device (BLE needs a real one, not a simulator)
	@cd $(APP) && flutter run --debug

release:  ## Build the standalone iOS app — AOT, no host, no debug session
	@cd $(APP) && flutter build ios --release

# `flutter install` never builds. On its own it ships whatever is already in
# build/ios/iphoneos, which after a `make debug` is the JIT bundle — installed
# quietly and under a release-sounding command. Hence the prerequisite.
install: release  ## Install the standalone app on the phone, then unplug
	@cd $(APP) && flutter install --release

apk:  ## Standalone Android build, debug-signed — sideload it anywhere
	@cd $(APP) && flutter build apk --release

icon:  ## Draw the app icon into the iOS, macOS and Android catalogues
	@# Writes into the project, not /tmp: the files it makes are the icon, and
	@# the catalogues already name them. Run it after editing
	@# $(APP)/assets/scanhippo.svg and commit what comes out.
	@cd $(APP) && flutter test tool/app_icon.dart

clean:
	@$(MAKE) -C $(HOST) clean
	@cd $(APP) && flutter clean
