#!/usr/bin/env bash
# Builds klogsrv-ps5.elf from src/ with the SDK in $PS5_PAYLOAD_SDK, and says whether it is the one kept here.
# The one kept here was built with ps5-payload-sdk at commit dfcd88c5, which knows firmware 14.23.
set -euo pipefail
cd "$(dirname "$0")"
: "${PS5_PAYLOAD_SDK:?export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk}"
out=$(mktemp -d)
cp src/main.c src/Makefile.ps5 "$out/"
make -C "$out" -f Makefile.ps5 VERSION_TAG=v0.9-sdk-dfcd88c5
if cmp -s "$out/klogsrv-ps5.elf" klogsrv-ps5.elf; then
    echo "same file as klogsrv-ps5.elf"
else
    echo "differs from klogsrv-ps5.elf: the new one is $out/klogsrv-ps5.elf"
fi
