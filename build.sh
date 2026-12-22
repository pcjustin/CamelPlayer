#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
# The Mac's build.cmd: build.sh [-Configuration Release|Debug] [-Test] [-NoPackage] [-Asan] [-Ubsan] [-Sanitizers]
set -eu
root=$(cd "$(dirname "$0")" && pwd)
configuration=Release test=0 package=1 sanitizers=
while [ $# -gt 0 ]; do
    case $1 in
    -Configuration) configuration=$2; shift ;;
    -Test) test=1 ;;
    -NoPackage) package=0 ;;
    -Asan) sanitizers=asan ;;
    -Ubsan) sanitizers=ubsan ;;
    -Sanitizers) sanitizers="asan ubsan tsan" ;;
    *) echo "unknown switch $1" >&2; exit 2 ;;
    esac
    shift
done
case $configuration in Release | Debug) ;; *) echo "-Configuration is Release or Debug" >&2; exit 2 ;; esac

export PATH="/opt/homebrew/bin:$HOME/.cargo/bin:$PATH"
export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}"
cd "$root"
free=$(df -g . | awk 'NR == 2 { print $4 }')
[ "$free" -ge 10 ] || echo "warning: only $free GB free" >&2

# The third-party libraries are not instrumented, so their containers' annotations would read as overflows, as on Windows.
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_container_overflow=0}"

# The bridge's Swift tests; a sanitizer's runtime has to be in the process that loads them from its start.
bridge_tests() {
    runtime=
    [ -z "$2" ] || runtime=$(clang -print-file-name="libclang_rt.$2_osx_dynamic.dylib")
    DYLD_INSERT_LIBRARIES=$runtime "$(xcrun -f xctest)" "build/$1/BridgeTests/BridgeTests.xctest"
}

suite() {
    cmake --preset "$1"
    cmake --build "build/obj/$1"
    "build/$1/tests/tests" --gtest_brief=1
    bridge_tests "$1" "${1#macos-}"
}

if [ -n "$sanitizers" ]; then
    for sanitizer in $sanitizers; do suite "macos-$sanitizer"; done
    exit
fi

preset=macos-$(echo "$configuration" | tr '[:upper:]' '[:lower:]')
cmake --preset "$preset"
cmake --build "build/obj/$preset"
if [ "$test" = 1 ]; then
    cargo clippy --locked --manifest-path rust/Cargo.toml --workspace --all-targets -- -D warnings
    cargo test --locked --manifest-path rust/Cargo.toml --workspace
    "build/$preset/tests/tests" --gtest_brief=1
    bridge_tests "$preset" ""
fi
if [ "$configuration" = Release ] && [ "$package" = 1 ]; then sh src/MacApp/package.sh; fi
