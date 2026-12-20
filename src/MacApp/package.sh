#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
# Puts build/macos-release/CamelPlayer/CamelPlayer.app into dist/CamelPlayer-<VERSION>-macos-arm64.dmg, with its SHA-256
# sums beside it (docs/Plan.md §8.6). Called by build.sh.
#
# Signed with the owner's certificate "CamelPlayer", made once in Keychain Access, so that the app keeps its identity, and
# with it the permissions macOS gave it, from one version to the next. Without it the signature is a new one every time,
# which does for a test and not for a release. CAMEL_SIGN_IDENTITY names another certificate.
set -eu
cd "$(dirname "$0")/../.."
name=CamelPlayer-$(head -1 VERSION)-macos-arm64
stage=dist/mac
app=$stage/CamelPlayer.app
resources=$app/Contents/Resources

identity=${CAMEL_SIGN_IDENTITY:-CamelPlayer}
if ! security find-identity -p codesigning | grep -qF "\"$identity\""; then
    echo "warning: no code-signing certificate named $identity; signing without one, not for a release" >&2
    identity=-
fi
sign() { codesign --force --timestamp=none --sign "$identity" "$@" 2>&1 | grep -v "replacing existing signature" >&2 || true; }

rm -rf "$stage"
mkdir -p "$stage"
cp -R build/macos-release/CamelPlayer/CamelPlayer.app "$app"
cp LICENSE "$resources/LICENSE.txt"
cp CHANGELOG.md THIRD-PARTY-NOTICES.md guide/*.md third_party/dependencies.json "$resources"
cp -R third_party/licenses "$resources/licenses"
xattr -cr "$app"

for library in "$app"/Contents/Frameworks/*.dylib; do sign "$library"; done
sign --identifier io.github.pcjustin.CamelPlayer.Updater "$app/Contents/Helpers/CamelUpdater"

# The installation check compares the app with this list. Signing the app writes the list's own hash into the program, which
# is therefore left out: its signature answers for it.
(cd "$app" && find Contents -type f ! -path Contents/MacOS/CamelPlayer | LC_ALL=C sort | while IFS= read -r file; do
    printf '%s  %s  %s\n' "$(shasum -a 256 "$file" | cut -c1-64)" "$(stat -f %z "$file")" "$file"
done) >"$stage/install-manifest.txt"
mv "$stage/install-manifest.txt" "$resources/install-manifest.txt"
sign "$app"
codesign --verify --deep --strict "$app"

ln -s /Applications "$stage/Applications"
cp src/MacApp/ReadMe.txt "$stage/Read me 請先看這裡.txt"
image=dist/$name.dmg
rm -f "$image"
hdiutil create -quiet -volname CamelPlayer -fs HFS+ -format ULMO -srcfolder "$stage" "$image"
(cd dist && shasum -a 256 "$name.dmg") >"dist/$name-SHA256SUMS.txt"
echo "packaged $image ($(($(stat -f %z "$image") / 1048576)) MB)"
