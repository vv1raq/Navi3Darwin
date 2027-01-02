#!/bin/bash
# Helper to run cargo commands inside WSL with the local spirv-tools on PATH.
export PATH="/home/vv1ra/.cargo/bin:/home/vv1ra/spirv-tools-pkg/root/usr/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"
cd /mnt/d/TestingSuite/Navi3Darwin/runtime || exit 1
exec "$@"
