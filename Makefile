# Scan Hippo — OBD-II tester on a salvaged StarLink connector.
#
# The firmware lives in src/. The website lives in website/, and is not served
# from here — see the `site` target.

SRC  := src

# Where hippoherd is checked out. Scan Hippo's website is written here and
# served from there — see the `site` target.
HERD ?= $(CURDIR)/../../../js/projects/hippoherd

.DEFAULT_GOAL := help
.PHONY: help check site clean

help:  ## Show this help
	@grep -E '^[a-z0-9-]+:.*?## ' $(firstword $(MAKEFILE_LIST)) \
		| awk 'BEGIN{FS=":.*?## "}{printf "  \033[1m%-10s\033[0m %s\n", $$1, $$2}'

check:  ## Run both host suites — no board, no Arduino toolchain
	$(MAKE) -C $(SRC)/test/host check

site:  ## Copy the site into hippoherd's Scan Hippo page
	@# Scan Hippo has no site of its own. hippoherd.com/scanhippo IS its site,
	@# and this repository is where that site is written — so this is the one
	@# direction the copy ever goes. hippoherd's generator leaves that one page
	@# alone rather than overwriting it; see `externalSite` in its
	@# content/hippos.mjs, which is what makes this safe.
	@test -d "$(HERD)" || { \
	  echo "make site: no hippoherd checkout at $(HERD)"; \
	  echo "  Clone jfigge/hippoherd beside this repo, or pass HERD=<path>."; \
	  exit 1; }
	@# --exclude .DS_Store because Finder leaves one in any directory it has
	@# been asked to show, and it would otherwise be published and committed.
	rsync -a --delete --exclude .DS_Store website/ "$(HERD)/website/scanhippo/"
	@echo "→ $(HERD)/website/scanhippo/"
	@echo "  Commit and push there; the Pages workflow deploys it."

clean:  ## Remove host test binaries
	$(MAKE) -C $(SRC)/test/host clean
