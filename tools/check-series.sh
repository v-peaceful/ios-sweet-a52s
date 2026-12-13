#!/usr/bin/env bash
# check-series.sh [XNU_TREE]
#
# Apply the SWEET patch series to a real xnu source tree exactly the way the
# CI build does (plan/ci/xnu.yml -> darwin-xnu-build build.sh): the *.sh
# staging scripts first, then every *.patch in sorted order with `git apply`.
#
# The build script only WARNS about a patch that no longer applies and goes
# on without it, so a green CI run does not prove that every patch was used.
# This check stops at the first patch that fails and says which one.
#
# It needs no macOS tools: the one thing the staging scripts ask xcrun for
# is a path to TargetConditionals.h, which is stubbed here.
#
#   git clone --branch xnu-8796.141.3 --depth 1 \
#       https://github.com/apple-oss-distributions/xnu.git ~/a52s/xnu
#   bash plan/tools/check-series.sh ~/a52s/xnu
#
# The tree is reset first (git reset --hard + git clean -fdx), so use a
# tree that exists only for this check.
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
PATCHES="$HERE/../xnu/patches"
TREE=${1:-$HOME/a52s/xnu}

fail() { echo "FAIL: $*" >&2; exit 1; }

[ -d "$TREE/.git" ] || fail "$TREE is not a git tree"
REMOTE=$(git -C "$TREE" remote get-url origin 2>/dev/null)
case "$REMOTE" in
    *apple-oss-distributions/xnu*) ;;
    *) fail "refusing to reset $TREE: its origin is '$REMOTE', not Apple's xnu" ;;
esac
[ "$(git -C "$TREE" describe --tags --exact-match 2>/dev/null)" = "xnu-8796.141.3" ] || \
    echo "warning: $(git -C "$TREE" describe --tags --always) is not xnu-8796.141.3"

# ---- what the staging scripts expect from the environment
export MACHINE_CONFIG=SWEET MACOS_VERSION=13.5
STUB=$(mktemp -d)
trap 'rm -rf "$STUB"' EXIT
mkdir -p "$STUB/bin" "$STUB/sdk/usr/include"
: > "$STUB/sdk/usr/include/TargetConditionals.h"
cat > "$STUB/bin/xcrun" <<EOF
#!/bin/sh
# only "xcrun --sdk macosx --show-sdk-path" is ever asked for here
echo "$STUB/sdk"
EOF
chmod +x "$STUB/bin/xcrun"
export PATH="$STUB/bin:$PATH"

git -C "$TREE" reset -q --hard
git -C "$TREE" clean -fdxq

cd "$TREE" || fail "cannot enter $TREE"

# ---- staging scripts (glob order, as in build.sh)
shopt -s nullglob
SCRIPTS=("$PATCHES"/*.sh)
PATCHLIST=("$PATCHES"/*.patch)
shopt -u nullglob
[ ${#PATCHLIST[@]} -gt 0 ] || fail "no patches in $PATCHES"

for s in "${SCRIPTS[@]}"; do
    printf 'script %s ... ' "$(basename "$s")"
    if out=$(bash "$s" 2>&1); then
        echo "ok"
    else
        echo
        echo "$out"
        fail "staging script $(basename "$s")"
    fi
done

# ---- patches, in the same glob order build.sh uses
n=0
for p in "${PATCHLIST[@]}"; do
    if out=$(git apply --check "$p" 2>&1); then
        git apply "$p" || fail "$(basename "$p"): applied the check but not the real run"
        n=$((n + 1))
    else
        echo "$out"
        fail "$(basename "$p") does not apply (after $n patches)"
    fi
done
echo
echo "OK: $n patches applied, ${#SCRIPTS[@]} staging scripts run"
echo "tree: $TREE"
