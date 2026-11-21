#!/bin/bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
cd "$here/../../tools/memory-model"
root=${HERD_ROOT:-$HOME/os-lock/rwsem-pi-rtbase-investigation/tools}
lib=$root/deps/usr/lib/x86_64-linux-gnu
"$lib/ld-linux-x86-64.so.2" --library-path "$lib" "$root/herd/usr/bin/herd7" -set-libdir "$root/herd/usr/share/herdtools7/herd" -version
"$lib/ld-linux-x86-64.so.2" --library-path "$lib" "$root/herd/usr/bin/herd7" -set-libdir "$root/herd/usr/share/herdtools7/herd" -conf linux-kernel.cfg "$here"/*.litmus
