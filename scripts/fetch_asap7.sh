#!/bin/sh
# Downloads the 15 ASAP7 7.5-track slow-corner (SS) NLDM libraries used in the
# benchmarks from the public ASAP7 repository (BSD-3 license) into lib/ as
# .lib.gz. Needs curl and one of 7z / 7zz / bsdtar to unpack the .7z files.
set -eu
cd "$(dirname "$0")/.."
base=https://raw.githubusercontent.com/The-OpenROAD-Project/asap7sc7p5t_28/main/LIB/NLDM
if command -v 7z >/dev/null; then unpack="7z x -y"
elif command -v 7zz >/dev/null; then unpack="7zz x -y"
elif command -v bsdtar >/dev/null; then unpack="bsdtar -xf"
else echo "need 7z, 7zz or bsdtar to unpack .7z files" >&2; exit 1
fi
mkdir -p lib
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for vt in LVT RVT SLVT; do
  for f in AO_${vt}_SS_nldm_211120 OA_${vt}_SS_nldm_211120 SIMPLE_${vt}_SS_nldm_211120 \
           INVBUF_${vt}_SS_nldm_220122 SEQ_${vt}_SS_nldm_220123; do
    name=asap7sc7p5t_$f.lib
    [ -f "lib/$name.gz" ] && continue
    echo "fetching $name"
    curl -sSfL -o "$tmp/$name.7z" "$base/$name.7z"
    (cd "$tmp" && $unpack "$name.7z" >/dev/null)
    gzip -c "$tmp/$name" > "lib/$name.gz"
    rm -f "$tmp/$name" "$tmp/$name.7z"
  done
done
ls lib | wc -l | xargs echo "libraries in lib/:"
