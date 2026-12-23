#!/bin/bash

set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

filename="odyssey_downgrade"
icon="romfs/icon/odyssey_downgrade.jpg"

# Stop early if the icon isn't in the checkout
if [ ! -f "$icon" ] ; then
  echo "Error: icon not found: $icon" >&2
  echo "Files in romfs/icon:" >&2
  ls -la ./romfs/icon >&2 || true
  exit 1
fi

# Always put the source folder back, even if the build fails
restore_source() {
  rm -f ./source/main.c
  if [ -f ./main.cpp ] ; then
    mv ./main.cpp ./source/main.cpp
  fi
}
trap restore_source EXIT

# Clean-up from last build
rm -rf ./out/
mkdir -p ./out/

if [ -f ./source/main.cpp ] ; then
  mv ./source/main.cpp ./main.cpp
fi

make BUILD_TYPE="$filename" clean_all

# Build odyssey_downgrade.nro
cp "./$filename.c" ./source/main.c

make BUILD_TYPE="$filename" -j"$(nproc)"

cp "./$filename.nro" "./out/$filename.nro"
cp "./$filename.elf" "./out/$filename.elf"

# Post build clean-up
make BUILD_TYPE="$filename" clean_all
