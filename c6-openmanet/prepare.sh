#!/usr/bin/env bash
set -euo pipefail
bundle="$(cd "$(dirname "$0")" && pwd)"
destination="${1:?Usage: bash prepare.sh NEW_CHECKOUT_DIRECTORY}"
# Refuse any existing path: preparation never overwrites another checkout.
if [[ -e "$destination" || -L "$destination" ]]; then
  echo 'Destination already exists; choose a new directory.' >&2; exit 1
fi
git clone --no-checkout https://github.com/teapotlaboratories/rimba.git "$destination"
git -C "$destination" checkout --detach bd296b5f4e18c96ba954d13888431290d49f2f57
git -C "$destination" submodule update --init components/halow vendor/morse-firmware
[[ "$(git -C "$destination/components/halow" rev-parse HEAD)" == b9907a948a63acd55e525a3dd3348c6806994dfc ]]
[[ "$(git -C "$destination/vendor/morse-firmware" rev-parse HEAD)" == fd41e1cffa7ab3cda88503f37e1cb05a3098be31 ]]
git -C "$destination/components/halow" apply --check "$bundle/patches/halow-c6-mesh.patch"
git -C "$destination/components/halow" apply "$bundle/patches/halow-c6-mesh.patch"
cp -R "$bundle/overlay/." "$destination/"
cp "$bundle/build.sh" "$destination/tools/build-c6-port.sh"
cp "$bundle/README.md" "$destination/C6-PORT.md"
echo "Prepared $destination. Read C6-PORT.md before building or flashing."
