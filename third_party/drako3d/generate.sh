#!/bin/bash
# Generates drako3d's headers for GPU_ARCH=ampere the way its Makefile does (VPATH: source/ampere before source/maxwell).
set -e
SRC=$1   # drako3d checkout
OUT=$2   # generated/ folder
mkdir -p "$OUT"
cd "$OUT"
pick() { if [ -f "$SRC/source/ampere/$1" ]; then echo "$SRC/source/ampere/$1"; else echo "$SRC/source/maxwell/$1"; fi; }
defs=$( (cd "$SRC/source/ampere" && ls *.def; cd "$SRC/source/maxwell" && ls *.def) | sort -u)
mmes=$( (cd "$SRC/source/ampere" && ls *.mme; cd "$SRC/source/maxwell" && ls *.mme) | sort -u)
defpaths=""
for d in $defs; do
  p=$(pick $d); n=${d%.def}; defpaths="$defpaths $p"
  if [[ $n == *_3d ]]; then drakodef -h $n.h -m $n.mme "$p"; else drakodef -h $n.h "$p"; fi
done
mmepaths=""
for m in $mmes; do mmepaths="$mmepaths $(pick $m)"; done
drakomme --isa=turing -o mme_macros.h engine_3d.mme $mmepaths
python3 "$SRC/source/ampere/method_names_gen.py" -o method_names.h $defpaths
ls -la
