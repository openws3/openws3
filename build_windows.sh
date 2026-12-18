#!/usr/bin/env bash
set -euo pipefail
command -v make >/dev/null || { echo "Missing make. Install it in MSYS2."; exit 1; }
command -v sdcc >/dev/null || { echo "Missing sdcc. Install SDCC 4.x and add it to PATH."; exit 1; }
command -v makebin >/dev/null || { echo "Missing makebin. Add the SDCC tools folder to PATH."; exit 1; }
command -v python3 >/dev/null || { echo "Missing python3. Install it in MSYS2."; exit 1; }
make clean
make test
make all
echo
echo "Build complete:"
echo "  build/fw.bin"
echo "  build/openws3.html"
