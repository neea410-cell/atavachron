#!/bin/bash
# Atavachron for macOS, built and checked on a Mac - a GitHub Actions runner or one's own: the plug-in for Apple Silicon
# and Intel in one file, in a VST3 bundle and an Audio Unit (v2) bundle, both signed ad hoc; then vst3_check, Steinberg's
# validator and pluginval on the VST3, and Apple's auval (what Logic runs) and pluginval on the AU.
#   vst3/build_mac.sh [--check] [--validate]
# zig 0.17.1 is $ZIG, else the zig on PATH. Steinberg's SDK (for the validator only) and pluginval are fetched on first
# use. What it writes goes to vst3/build/mac: the bundle, Atavachron-mac.zip, the reports.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
firmware=$(cd "$here/.." && pwd)
name=Atavachron
sdk_version=v3.8.1_build_84
version=$(sed -n 's/^constexpr char kVersion\[\] = "\(.*\)";$/\1/p' "$here/multitap_vst3.cpp")
zig=${ZIG:-zig}
check=0
validate=0
for argument in "$@"; do
    case $argument in
        --check) check=1 ;;
        --validate) validate=1 ;;
        *) echo "unknown: $argument"; exit 2 ;;
    esac
done

out=$here/build/mac
rm -rf "$out"
mkdir -p "$out/obj"
export ZIG_GLOBAL_CACHE_DIR=${ZIG_GLOBAL_CACHE_DIR:-$firmware/toolchain/zig-cache}
export ZIG_LOCAL_CACHE_DIR=$ZIG_GLOBAL_CACHE_DIR

# The same flags as on Windows and Linux: -ffp-contract=off computes as the firmware does (no fused multiply-adds,
# which ARM would otherwise use); macOS 11 for Apple Silicon, 10.13 for Intel.
flags=(-std=c++17 -O2 -ffp-contract=off -Wall -Wextra -mcpu=baseline)
for arch in arm64 x86_64; do
    if [ "$arch" = arm64 ]; then target=aarch64-macos.11.0; else target=x86_64-macos.10.13; fi
    "$zig" c++ "${flags[@]}" -shared -fPIC -fvisibility=hidden -target "$target" -Wl,-install_name,@rpath/$name \
        "$here/multitap_vst3.cpp" -o "$out/obj/$name-$arch"
    "$zig" c++ "${flags[@]}" -target "$target" "$here/vst3_check.cpp" -o "$out/obj/vst3_check-$arch"
    "$zig" c++ "${flags[@]}" -target "$target" "$here/au_check.cpp" -o "$out/obj/au_check-$arch"
done

# The VST3 bundle: one file for both processors, Info.plist, PkgInfo; signed ad hoc as a whole.
bundle=$out/$name.vst3
mkdir -p "$bundle/Contents/MacOS"
lipo -create -output "$bundle/Contents/MacOS/$name" "$out/obj/$name-arm64" "$out/obj/$name-x86_64"
sed "s/@VERSION@/$version/g" "$here/mac/Info-vst3.plist" > "$bundle/Contents/Info.plist"
printf 'BNDL????' > "$bundle/Contents/PkgInfo"
codesign --force --sign - --timestamp=none "$bundle"
lipo -create -output "$out/vst3_check" "$out/obj/vst3_check-arm64" "$out/obj/vst3_check-x86_64"
codesign --force --sign - --timestamp=none "$out/vst3_check"
lipo -create -output "$out/au_check" "$out/obj/au_check-arm64" "$out/obj/au_check-x86_64"
codesign --force --sign - --timestamp=none "$out/au_check"
echo "built: $bundle ($(lipo -archs "$bundle/Contents/MacOS/$name"), $(stat -f %z "$bundle/Contents/MacOS/$name") bytes)"

# The Audio Unit: the same file in a component bundle whose Info.plist names its factory (AudioComponents).
component=$out/$name.component
mkdir -p "$component/Contents/MacOS"
cp "$bundle/Contents/MacOS/$name" "$component/Contents/MacOS/$name"
IFS=. read -r major minor patch <<< "$version"
au_version=$(( (major << 16) | (minor << 8) | patch ))
sed -e "s/@VERSION@/$version/g" -e "s/@AUVERSION@/$au_version/g" "$here/mac/Info-au.plist" > "$component/Contents/Info.plist"
printf 'BNDL????' > "$component/Contents/PkgInfo"
codesign --force --sign - --timestamp=none "$component"
echo "built: $component"

# The archive a release carries for macOS: both bundles and the texts, as for Windows and Linux.
stage=$(mktemp -d)
cp -R "$bundle" "$component" "$stage/"
for text in README.txt README_RU.txt LICENSE.txt THIRD-PARTY-NOTICES.txt; do
    if [ -f "$here/package/$text" ]; then cp "$here/package/$text" "$stage/"; fi
done
(cd "$stage" && zip -q -r -y "$out/$name-mac.zip" "$name.vst3" "$name.component" ./*.txt)
rm -rf "$stage"

failures=0
if [ $check = 1 ]; then
    # The sound against the pedal played directly, the state, the edits - as on Linux.
    set +e
    "$out/vst3_check" "$bundle/Contents/MacOS/$name" "$out/check" > "$out/check.txt" 2>&1
    code=$?
    set -e
    grep '^FAIL' "$out/check.txt" || true
    echo "vst3_check ($(uname -m)): $(tail -n 1 "$out/check.txt")"
    [ $code = 0 ] || failures=$((failures + 1))

    # The bank harness includes process interruption and two real process writers.
    if [ "$(uname -m)" = arm64 ]; then bank_target=aarch64-macos.11.0; else bank_target=x86_64-macos.10.13; fi
    if "$zig" c++ "${flags[@]}" -target "$bank_target" "$here/bank_check.cpp" -o "$out/obj/bank_check" > "$out/bank-build.txt" 2>&1 \
        && codesign --force --sign - --timestamp=none "$out/obj/bank_check" >> "$out/bank-build.txt" 2>&1; then
        if ! python3 "$here/bank_check_processes.py" "$out/obj/bank_check" "$out" > "$out/bank-check.txt" 2>&1; then
            failures=$((failures + 1))
        fi
        echo "bank_check ($(uname -m)): $(tail -n 1 "$out/bank-check.txt")"
    else
        cat "$out/bank-build.txt"
        failures=$((failures + 1))
    fi
fi

if [ $validate = 1 ]; then
    # Steinberg's validator, built from their SDK with its own CMake files (no plug-in examples, no VSTGUI).
    sdk=$firmware/reference/vst3sdk-mac
    if [ ! -d "$sdk" ]; then
        git -c advice.detachedHead=false clone --quiet --depth 1 --branch $sdk_version --recurse-submodules --shallow-submodules \
            https://github.com/steinbergmedia/vst3sdk.git "$sdk"
    fi
    if [ ! -x "$sdk/build/bin/Release/validator" ]; then
        cmake -S "$sdk" -B "$sdk/build" -G Xcode -DSMTG_ENABLE_VSTGUI_SUPPORT=OFF -DSMTG_ENABLE_VST3_PLUGIN_EXAMPLES=OFF \
            -DSMTG_ENABLE_VST3_HOSTING_EXAMPLES=ON -DSMTG_CREATE_PLUGIN_LINK=OFF > "$out/sdk_cmake.txt" 2>&1
        cmake --build "$sdk/build" --config Release --target validator > "$out/sdk_build.txt" 2>&1
    fi
    validator=$(find "$sdk/build" -type f -name validator -perm -111 | head -n 1)
    set +e
    "$validator" -e "$bundle" > "$out/steinberg_validator.txt" 2>&1
    code=$?
    set -e
    result=$(grep -E 'Result: [0-9]+ tests passed, [0-9]+ tests failed' "$out/steinberg_validator.txt" | tail -n 1)
    echo "Steinberg's validator ($sdk_version, $(uname -m)): ${result:-no result} (exit $code)"
    if [ $code != 0 ] || ! echo "$result" | grep -q ' 0 tests failed'; then failures=$((failures + 1)); fi

    # pluginval, with its tests of the window.
    pluginval_folder=$firmware/toolchain/pluginval-mac
    if [ ! -x "$pluginval_folder/pluginval.app/Contents/MacOS/pluginval" ]; then
        mkdir -p "$pluginval_folder"
        curl -sSfL --retry 6 --retry-delay 10 --retry-all-errors https://github.com/Tracktion/pluginval/releases/latest/download/pluginval_macOS.zip \
            -o "$pluginval_folder/p.zip"
        (cd "$pluginval_folder" && unzip -o -q p.zip && rm p.zip)
    fi
    set +e
    "$pluginval_folder/pluginval.app/Contents/MacOS/pluginval" --strictness-level 10 --timeout-ms 120000 \
        --vst3validator "$validator" --validate "$bundle" > "$out/pluginval.txt" 2>&1
    code=$?
    set -e
    groups=$(grep -c '^Starting tests in: ' "$out/pluginval.txt" || true)
    if [ $code = 0 ] && grep -q '^SUCCESS' "$out/pluginval.txt"; then
        echo "pluginval ($(uname -m)), strictness 10: $groups groups of tests, all passed"
    else
        echo "pluginval ($(uname -m)): FAILED (exit $code)"
        grep -E '!!!|FAILED|failed' "$out/pluginval.txt" | head -n 20 || true
        failures=$((failures + 1))
    fi

    # The Audio Unit where the system looks for it, then auval - Apple's own check, the one Logic runs - and pluginval.
    components=$HOME/Library/Audio/Plug-Ins/Components
    mkdir -p "$components"
    rm -rf "$components/$name.component"
    cp -R "$component" "$components/"
    killall -9 AudioComponentRegistrar > /dev/null 2>&1 || true
    sleep 2
    # As Logic meets it: found by the system, played (to the bit as the VST3), its window asked for.
    mkdir -p "$out/check"
    set +e
    "$out/au_check" "$bundle/Contents/MacOS/$name" "$out/check" > "$out/au_check.txt" 2>&1
    code=$?
    set -e
    grep '^FAIL' "$out/au_check.txt" || true
    echo "au_check ($(uname -m)): $(tail -n 1 "$out/au_check.txt")"
    [ $code = 0 ] || failures=$((failures + 1))
    set +e
    auval -a > "$out/auval_list.txt" 2>&1
    auval -strict -v aufx Atvc ArcH > "$out/auval.txt" 2>&1
    code=$?
    set -e
    if [ $code = 0 ] && grep -q 'AU VALIDATION SUCCEEDED' "$out/auval.txt"; then
        echo "auval ($(uname -m)), strict: AU VALIDATION SUCCEEDED"
    else
        echo "auval ($(uname -m)): FAILED (exit $code)"
        grep -E -i 'error|fail|warning' "$out/auval.txt" | head -n 30 || true
        failures=$((failures + 1))
    fi
    set +e
    "$pluginval_folder/pluginval.app/Contents/MacOS/pluginval" --strictness-level 10 --timeout-ms 120000 \
        --validate "$components/$name.component" > "$out/pluginval_au.txt" 2>&1
    code=$?
    set -e
    groups=$(grep -c '^Starting tests in: ' "$out/pluginval_au.txt" || true)
    if [ $code = 0 ] && grep -q '^SUCCESS' "$out/pluginval_au.txt"; then
        echo "pluginval AU ($(uname -m)), strictness 10: $groups groups of tests, all passed"
    else
        echo "pluginval AU ($(uname -m)): FAILED (exit $code)"
        grep -E '!!!|FAILED|failed' "$out/pluginval_au.txt" | head -n 20 || true
        failures=$((failures + 1))
    fi
fi

exit $failures
