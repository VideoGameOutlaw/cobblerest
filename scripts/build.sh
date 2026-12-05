#!/bin/sh
# Builds without cmake: sh scripts/build.sh [output-dir] [extra compiler flags]
# CC and CFLAGS are honoured; COBBLEREST_UCONTEXT=1 selects the ucontext switch.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-"$root/build"}
[ $# -gt 0 ] && shift || true
cc=${CC:-cc}
flags="-std=c11 -O2 -Wall -Wextra -Werror -ffp-contract=off ${CFLAGS:-} $*"
[ "${COBBLEREST_UCONTEXT:-0}" = 1 ] && flags="$flags -DCOBBLEREST_UCONTEXT=1"
inc="-I$root/include -I$root/src -I$root/src/sim"
mkdir -p "$out"
objs=""
for f in "$root"/src/*.c "$root"/src/sim/*.c; do
  o="$out/$(basename "$f" .c).o"
  $cc $flags $inc -c "$f" -o "$o"
  objs="$objs $o"
done
tests=""
for f in "$root"/tests/*.c; do
  o="$out/test_$(basename "$f" .c).o"
  $cc $flags $inc -c "$f" -o "$o"
  tests="$tests $o"
done
$cc $flags $inc $objs "$root/tools/sim_main.c" -o "$out/cobblerest-sim"
$cc $flags $inc $objs "$root/tools/rta_main.c" -o "$out/cobblerest-rta"
$cc $flags $inc $objs "$root/bench/bench.c" -o "$out/cobblerest-bench"
$cc $flags $objs $tests -o "$out/cobblerest-tests"
# Some macOS setups stall on the first run of an unsigned binary; an ad-hoc
# signature is harmless everywhere else.
if [ "$(uname)" = Darwin ] && command -v codesign > /dev/null 2>&1; then
  for b in sim rta bench tests; do codesign -s - -f "$out/cobblerest-$b" 2> /dev/null || true; done
fi
echo "built $out/cobblerest-sim, cobblerest-rta, cobblerest-bench and cobblerest-tests"
