#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
# icon.sh <picture> <icns>: the app's icon in the sizes macOS asks for.
set -e
set_=$(mktemp -d)/CamelPlayer.iconset
mkdir "$set_"
for size in 16 32 128 256 512; do
    sips -s format png -z $size $size "$1" --out "$set_/icon_${size}x${size}.png" > /dev/null
    sips -s format png -z $((size * 2)) $((size * 2)) "$1" --out "$set_/icon_${size}x${size}@2x.png" > /dev/null
done
iconutil -c icns "$set_" -o "$2"
