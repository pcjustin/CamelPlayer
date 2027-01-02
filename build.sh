#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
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
    -Fuzz) sanitizers=fuzz ;;
    -Sanitizers) sanitizers="asan ubsan tsan fuzz" ;;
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

export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_container_overflow=0}"

bridge_tests() {
    runtime=
    [ -z "$2" ] || runtime=$(clang -print-file-name="libclang_rt.$2_osx_dynamic.dylib")
    DYLD_INSERT_LIBRARIES=$runtime "$(xcrun -f xctest)" "build/$1/BridgeTests/BridgeTests.xctest"
}

real_time_tests() {
    DYLD_INSERT_LIBRARIES=$(/opt/homebrew/opt/llvm/bin/clang -print-file-name=libclang_rt.rtsan_osx_dynamic.dylib) \
        RTSAN_OPTIONS=suppressions=tests/mac_tests/RealTimeThread.supp \
        "build/$1/tests/tests" --gtest_brief=1 --gtest_also_run_disabled_tests --gtest_filter='RealTimeThread.*'
}

cpp_tests() {
    mkdir -p build/logs
    parts= failed=
    trap 'kill $parts 2>/dev/null; exit 130' INT TERM
    for part in 0 1 2; do
        GTEST_TOTAL_SHARDS=3 GTEST_SHARD_INDEX=$part "build/$1/tests/tests" --gtest_brief=1 \
            >"build/logs/$1-tests-$part.log" 2>&1 &
        parts="$parts $!"
    done
    part=0
    for process in $parts; do
        log=build/logs/$1-tests-$part.log
        wait "$process" || { echo "C++ tests, part $part of 0 to 2, failed, see $log" >&2; failed=1; }
        grep -E '^\[  (PASSED|FAILED|SKIPPED)' "$log" || true
        part=$((part + 1))
    done
    trap - INT TERM
    [ -z "$failed" ]
}

suite() {
    cmake --preset "$1"
    cmake --build "build/obj/$1"
    cpp_tests "$1"
    bridge_tests "$1" "${1#macos-}"
}

fuzz() {
    cmake --preset macos-fuzz
    cmake --build build/obj/macos-fuzz --target network zip
    (cd rust/camel_codecs && cargo +nightly-aarch64-apple-darwin fuzz build --target-dir ../../build/cargo-fuzz)
    mkdir -p build/logs
    xargs -P 4 -n 3 sh -c '
        name=$(basename "$1") log=build/logs/fuzz-$(basename "$1").log
        mkdir -p "build/fuzz/$name"
        "$1" "build/fuzz/$name" "$2" -max_total_time=600 -timeout=10 -rss_limit_mb=2048 "-max_len=$3" \
            "-artifact_prefix=build/fuzz/$name-" >"$log" 2>&1 || { echo "fuzzing $name failed, see $log" >&2; exit 1; }
        echo "$name: $(grep "^Done" "$log")"' sh <<END
$1/probe tests/fixtures 131072
$1/flac rust/camel_codecs/fuzz/seeds/flac 65536
$1/pcm rust/camel_codecs/fuzz/seeds/pcm 4096
$1/dsd rust/camel_codecs/fuzz/seeds/dsd 16384
$1/alac rust/camel_codecs/fuzz/seeds/alac 16384
$1/aac rust/camel_codecs/fuzz/seeds/aac 16384
$1/ape rust/camel_codecs/fuzz/seeds/ape 16384
$1/adpcm rust/camel_codecs/fuzz/seeds/adpcm 4096
$1/dts rust/camel_codecs/fuzz/seeds/dts 16384
$1/mp3 rust/camel_codecs/fuzz/seeds/mp3 16384
$1/tags rust/camel_codecs/fuzz/seeds/tags 32768
build/macos-fuzz/fuzz/network src/Tools/fuzz/seeds/network 131072
build/macos-fuzz/fuzz/zip src/Tools/fuzz/seeds/zip 131072
END
}

if [ -n "$sanitizers" ]; then
    for sanitizer in $sanitizers; do
        case $sanitizer in
        fuzz) fuzz build/cargo-fuzz/aarch64-apple-darwin/release ;;
        *) suite "macos-$sanitizer" ;;
        esac
    done
    exit
fi

preset=macos-$(echo "$configuration" | tr '[:upper:]' '[:lower:]')
if [ "$configuration" = Release ] && [ "$package" = 1 ]; then rm -rf "build/$preset/CamelPlayer/CamelPlayer.app"; fi
cmake --preset "$preset"
cmake --build "build/obj/$preset"
if [ "$test" = 1 ]; then
    cargo clippy --locked --manifest-path rust/Cargo.toml --workspace --all-targets -- -D warnings
    cargo test --locked --manifest-path rust/Cargo.toml --workspace
    cpp_tests "$preset"
    real_time_tests "$preset"
    bridge_tests "$preset" ""
fi
if [ "$configuration" = Release ] && [ "$package" = 1 ]; then sh src/MacApp/package.sh; fi
