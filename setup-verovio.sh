#!/bin/sh
# Fetches Verovio 6.5.0, applies patches/ and builds the static library.
set -e
cd "$(dirname "$0")"
if [ ! -d third_party/verovio ]; then
    git clone --depth 1 --branch version-6.5.0 https://github.com/rism-digital/verovio third_party/verovio
    for p in patches/*.patch; do
        (cd third_party/verovio && git apply --include='src/*' --include='include/*' --include='libmei/addons/*' "../../$p")
    done
fi
cmake -S verovio-lib -B verovio-lib/build
cmake --build verovio-lib/build -j 10
