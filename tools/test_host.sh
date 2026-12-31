#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp="$(mktemp -d)"
trap 'rm -f "$tmp/controller" "$tmp/pad" "$tmp/pad_radio"; rmdir "$tmp"' EXIT
for item in controller pad; do
    cc -std=c11 -O1 -Wall -Wextra -Werror -Imain "tests/test_$item.c" main/controller.c main/passport_pad.c main/tideline/stroke.c -lm -o "$tmp/$item"
    "$tmp/$item"
done
cc -std=c11 -O1 -Wall -Wextra -Werror -Itests/radio_stubs -Imain tests/test_pad_radio.c main/pad_radio.c -o "$tmp/pad_radio"
"$tmp/pad_radio"
node tools/check_motion_pad_sdk.cjs "$tmp/pad"
python3 -B tests/test_package_pad.py
python3 -B tools/check_pad_ui.py "$@"
