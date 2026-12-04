#!/bin/sh
# Copyright 2026 Jason Figge
# SPDX-License-Identifier: GPL-3.0-or-later
#
# changelog.sh — the herd's CHANGELOG.md stamper. The same file, byte for byte,
# is in every hippo repository that keeps a CHANGELOG.md; copy it from
# jfigge/hippoherd's scripts/ rather than editing a copy.
#
# The format it holds a changelog to, and that hippoherd.com reads:
#
#     # Changelog
#
#     Any prose you like, up to the first "## " heading.
#
#     ## Unreleased
#
#     - One line per change, newest first
#
#     ## 1.2.0 — 2026-12-04
#
#     - Every entry is a single line: a summary, not a paragraph
#
# Below the first "## " heading every non-blank line is a "## " heading or a
# "- " bullet. A bullet that wraps onto a second line is an error, because the
# site shows each entry as one line and would otherwise drop the rest.
#
#   sh scripts/changelog.sh check [FILE]            # the format, and an Unreleased heading
#   sh scripts/changelog.sh pending [FILE]          # check, and Unreleased has an entry
#   sh scripts/changelog.sh release X.Y.Z [FILE]    # Unreleased becomes "## X.Y.Z — today"
#
# FILE defaults to CHANGELOG.md. `release` is what each repository's release
# step runs, before its "Release vX.Y.Z" commit; it leaves an empty Unreleased
# heading at the top for the next change. CHANGELOG_DATE overrides today's date.
set -eu

die() {
  echo "changelog.sh: $*" >&2
  exit 1
}

cmd=${1:-}
[ -n "$cmd" ] || die "usage: changelog.sh check|pending [FILE] | release X.Y.Z [FILE]"
shift

if [ "$cmd" = release ]; then
  version=${1:-}
  [ -n "$version" ] || die "release needs a version: changelog.sh release X.Y.Z [FILE]"
  shift
  echo "$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || die "'$version' is not X.Y.Z"
fi

file=${1:-CHANGELOG.md}
[ -f "$file" ] || die "no $file"

# The format check. Prints every offending line, with its number, and fails if
# there was one.
check() {
  awk '
    /^## / { headed = 1; if ($0 ~ /^## Unreleased[ \t]*$/) unreleased = 1; next }
    !headed || /^[ \t]*$/ || /^- [^ \t]/ { next }
    { printf "%s:%d: not a heading or a one-line \"- \" entry: %s\n", FILENAME, NR, $0; bad = 1 }
    END {
      if (!unreleased) { printf "%s: no \"## Unreleased\" heading\n", FILENAME; bad = 1 }
      exit bad
    }
  ' "$1" >&2 || die "$1 is not in the changelog format (see the top of scripts/changelog.sh)"
}

# How many entries are waiting under Unreleased.
pending() {
  awk '
    /^## / { inside = ($0 ~ /^## Unreleased[ \t]*$/); next }
    inside && /^- / { n++ }
    END { print n + 0 }
  ' "$1"
}

case "$cmd" in
  check)
    check "$file"
    ;;
  pending)
    check "$file"
    [ "$(pending "$file")" -gt 0 ] || die "nothing under \"## Unreleased\" in $file — add a line for each change first"
    ;;
  release)
    check "$file"
    [ "$(pending "$file")" -gt 0 ] || die "nothing under \"## Unreleased\" in $file — add a line for each change first"
    if grep -Eq "^## $(echo "$version" | sed 's/\./\\./g')([^0-9.]|$)" "$file"; then
      die "$file already has a $version section"
    fi
    date=${CHANGELOG_DATE:-$(date +%Y-%m-%d)}
    tmp="$file.tmp.$$"
    awk -v v="$version" -v d="$date" '
      !done && /^## Unreleased[ \t]*$/ { print; print ""; print "## " v " — " d; done = 1; next }
      { print }
    ' "$file" >"$tmp" && mv "$tmp" "$file"
    echo "$file: Unreleased is now $version — $date"
    ;;
  *)
    die "unknown command '$cmd' (check, pending or release)"
    ;;
esac
