#!/bin/zsh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Builds one board's image for every on/off combination of the Tools switches, then a release image and manifest of
# each (tools/release.py), for tools/offline_pack.py. Run from anywhere; the build trees are removed after each.
#   tools/offline_variants.sh BOARD VERSION OUTDIR
set -u
if [ $# -ne 3 ]; then echo "usage: $0 BOARD VERSION OUTDIR" >&2; exit 2; fi
BOARD=$1 VERSION=$2 OUT=${3:A}
ROOT=${0:A:h:h}
cd $ROOT
PY=$(tools/rfoundry_python.sh) || exit 1
export RFOUNDRY_PYTHON=$PY
mkdir -p $OUT
TOOLS=(SSTV FOX PARROT LOCATOR)	# the order of the key's digits; tools/offline_pack.py has the same list
for m in {0..15}; do
	flags=() key=""
	for i in {1..4}; do
		if (( (m >> (i - 1)) & 1 )); then key="${key}1"; else key="${key}0"; flags+=("CONFIG_${TOOLS[$i]}=n"); fi
	done
	dir=build/v-$BOARD-$key
	echo "== $key ${flags[*]:-}"
	if ! make BOARD=$BOARD BUILD=$dir -j$(sysctl -n hw.ncpu 2>/dev/null || nproc) "${flags[@]}" > $OUT/build-$key.log 2>&1; then echo "FAILED $key"; continue; fi
	grep -E "^ +(FLASH|RAM):" $OUT/build-$key.log
	if grep -q "warning:" $OUT/build-$key.log; then echo "WARNINGS $key"; fi
	feats=$(make -s BOARD=$BOARD "${flags[@]}" print-config | tr ' ' '\n' | grep '=y$' | cut -d= -f1 | paste -sd, -)
	mkdir -p $OUT/$key
	$PY tools/release.py --board $BOARD --version $VERSION --bin $dir/rfoundry_$BOARD.bin --out $OUT/$key --features "$feats" > $OUT/release-$key.log 2>&1 || echo "RELEASE FAILED $key"
	rm -rf $dir
done
echo "all done"
