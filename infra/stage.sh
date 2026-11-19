#!/usr/bin/env bash
# Uploads a source tarball of HEAD (clean tree only) and the abstraction if not yet in GCS.
. "$(dirname "$0")/lib.sh"
git diff --quiet HEAD -- || die "working tree has uncommitted changes; commit before staging"
sha="$(git rev-parse --short=12 HEAD)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
git archive --format=tar.gz -o "$tmp/src-$sha.tar.gz" HEAD
g storage cp "$tmp/src-$sha.tar.gz" "gs://$BUCKET/src/src-$sha.tar.gz"
if g storage ls "gs://$BUCKET/abstraction/$ABS/meta.json" >/dev/null 2>&1; then
  echo "abstraction $ABS already staged"
else
  [ -f "$ABS_DIR/meta.json" ] || die "no abstraction at $ABS_DIR"
  g storage cp -r "$ABS_DIR"/* "gs://$BUCKET/abstraction/$ABS/"
fi
echo "staged src-$sha"
