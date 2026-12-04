# scanhippo — firmware and app in one repo.
#
#   make check     everything that can be verified without hardware
#   make debug     run the app on an attached device, tethered to this Mac
#   make mac       run the app on this Mac, using its own Bluetooth radio
#   make install   put a standalone release build on the phone, then unplug
#   make site      copy website/ into hippoherd, where it is this project's site
#   make release   VERSION=x.y.z: stamp CHANGELOG.md, set the version, commit, tag

SHELL := /bin/bash
APP   := src/app
HOST  := src/test/host

# Where hippoherd is checked out. Scan Hippo's website is written here and
# served from there — see the `site` target.
HERD  ?= $(CURDIR)/../../../js/projects/hippoherd

.PHONY: help check firmware analyze test debug mac ios-release install apk icon site clean release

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

# -d macos, not a bare `flutter run`: with a phone plugged in that picks the
# phone, and this target exists precisely for when you do not want it to. The
# Mac scans with its own radio, so the board is reachable with nothing attached
# but USB for the console -- which is the whole point during bring-up.
#
# It bonds like any other central, so it spends one of the board's two slots.
# `bonds` on the USB console shows what it took; `bonds forget <n>` gives it back.
mac:  ## Run the app on this Mac, using its own Bluetooth radio
	@cd $(APP) && flutter run -d macos

ios-release:  ## Build the standalone iOS app — AOT, no host, no debug session
	@cd $(APP) && flutter build ios --release

# `flutter install` never builds. On its own it ships whatever is already in
# build/ios/iphoneos, which after a `make debug` is the JIT bundle — installed
# quietly and under a release-sounding command. Hence the prerequisite.
install: ios-release  ## Install the standalone app on the phone, then unplug
	@cd $(APP) && flutter install --release

# A release: CHANGELOG.md's Unreleased section becomes the version's
# (scripts/changelog.sh, the herd's stamper — the same file as in
# jfigge/hippoherd), src/app/pubspec.yaml takes the version with its build number one
# higher, and the two are committed as "Release vx.y.z", tagged and pushed.
# The version must be above the current one, or equal to it while that has
# never been tagged (the first release of what the pubspec already names).
# hippoherd.com reads CHANGELOG.md for Scan Hippo's "What's changed" on its next
# deploy. YES=1 skips the question.
MAIN_BRANCH ?= main

release:  ## Release VERSION=x.y.z: stamp CHANGELOG.md, set the pubspec version, commit, tag, push
	@set -e; \
	NEW="$(VERSION)"; \
	if ! printf '%s' "$$NEW" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$$'; then \
		echo "Usage: make release VERSION=x.y.z   (got '$$NEW')"; exit 1; \
	fi; \
	CUR=$$(sed -n 's/^version: *//p' src/app/pubspec.yaml); \
	CURRENT=$${CUR%%+*}; BUILD=$${CUR#*+}; \
	[ "$$BUILD" != "$$CUR" ] || BUILD=0; \
	if git rev-parse -q --verify "refs/tags/v$$CURRENT" >/dev/null; then MIN=1; else MIN=0; fi; \
	if ! awk -v a="$$CURRENT" -v b="$$NEW" -v min="$$MIN" 'BEGIN { split(a, x, "."); split(b, y, "."); \
		for (i = 1; i <= 3; i++) { if (y[i] + 0 > x[i] + 0) exit 0; if (y[i] + 0 < x[i] + 0) exit 1 } exit (min ? 1 : 0) }'; then \
		echo "$$NEW is not above the current version, $$CURRENT."; exit 1; \
	fi; \
	BRANCH=$$(git rev-parse --abbrev-ref HEAD); \
	if [ "$$BRANCH" != "$(MAIN_BRANCH)" ]; then \
		echo "Releases are cut from $(MAIN_BRANCH); this is $$BRANCH."; exit 1; \
	fi; \
	if [ -n "$$(git status --porcelain --untracked-files=no)" ]; then \
		echo "Uncommitted changes: commit or stash them first."; git status --short --untracked-files=no; exit 1; \
	fi; \
	sh scripts/changelog.sh pending; \
	if grep -Eq "^## $$NEW( |$$)" CHANGELOG.md; then \
		echo "CHANGELOG.md already has a $$NEW section: that version is out."; exit 1; \
	fi; \
	echo "Fetching origin…"; \
	git fetch --quiet --tags origin; \
	if git rev-parse -q --verify "refs/tags/v$$NEW" >/dev/null; then \
		echo "Tag v$$NEW already exists."; exit 1; \
	fi; \
	if ! git merge-base --is-ancestor "origin/$(MAIN_BRANCH)" HEAD; then \
		echo "$(MAIN_BRANCH) is behind origin (or has diverged): pull first."; exit 1; \
	fi; \
	NEXT="$$NEW+$$((BUILD + 1))"; \
	echo ""; \
	echo "  Scan Hippo $$CUR → $$NEXT"; \
	echo "  check, stamp CHANGELOG.md, set src/app/pubspec.yaml, commit \"Release v$$NEW\","; \
	echo "  tag v$$NEW, push $(MAIN_BRANCH) and the tag."; \
	echo ""; \
	if [ "$(YES)" != "1" ]; then \
		printf "Release v$$NEW? [y/N] "; read ans; \
		case "$$ans" in y|Y|yes|YES) ;; *) echo "Not released."; exit 1 ;; esac; \
	fi; \
	$(MAKE) -s check || { echo "Checks failed: nothing was changed."; exit 1; }; \
	sh scripts/changelog.sh release "$$NEW"; \
	sed "s/^version: .*/version: $$NEXT/" src/app/pubspec.yaml > src/app/pubspec.yaml.tmp && mv src/app/pubspec.yaml.tmp src/app/pubspec.yaml; \
	git add CHANGELOG.md src/app/pubspec.yaml; \
	git commit -q -m "Release v$$NEW"; \
	git tag -a "v$$NEW" -m "Scan Hippo $$NEW"; \
	echo "Pushing $(MAIN_BRANCH) and v$${NEW}…"; \
	if ! git push -q --atomic origin "$(MAIN_BRANCH)" "v$$NEW"; then \
		echo ""; \
		echo "The push failed. The commit and tag are local:"; \
		echo "  retry:  git push --atomic origin $(MAIN_BRANCH) v$$NEW"; \
		echo "  undo:   git tag -d v$$NEW && git reset --hard HEAD~1"; \
		exit 1; \
	fi; \
	echo "  → v$$NEW ($$NEXT) is tagged; hippoherd.com lists it on its next deploy."

apk:  ## Standalone Android build, debug-signed — sideload it anywhere
	@cd $(APP) && flutter build apk --release

icon:  ## Draw the app icon into the iOS, macOS and Android catalogues
	@# Writes into the project, not /tmp: the files it makes are the icon, and
	@# the catalogues already name them. Run it after editing
	@# $(APP)/assets/scanhippo.svg and commit what comes out.
	@cd $(APP) && flutter test tool/app_icon.dart

site:  ## Copy the site into hippoherd's Scan Hippo page
	@# Scan Hippo has no site of its own: hippoherd.com/scanhippo IS its site,
	@# and this repository is where it is written, so this is the one direction
	@# the copy ever goes. hippoherd's generator leaves the page alone
	@# (`externalSite` in its content/hippos.mjs) except for the two slots it
	@# marks above the footer, which it fills: run after the copy.
	@test -d "$(HERD)" || { \
	  echo "make site: no hippoherd checkout at $(HERD)"; \
	  echo "  Clone jfigge/hippoherd, or pass HERD=<path>."; \
	  exit 1; }
	rsync -a --delete --exclude .DS_Store website/ "$(HERD)/website/scanhippo/"
	cd "$(HERD)" && node scripts/build-site.mjs >/dev/null
	@echo "→ $(HERD)/website/scanhippo/"
	@echo "  Commit and push there; the Pages workflow deploys it."

clean:
	@$(MAKE) -C $(HOST) clean
	@cd $(APP) && flutter clean
