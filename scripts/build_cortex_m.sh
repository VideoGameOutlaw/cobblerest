#!/bin/sh
# Cross-compiles the kernel with the ARMv7-M port and links the demo image.
# Needs arm-none-eabi-gcc; without it, falls back to a host syntax check.
# Usage: sh scripts/build_cortex_m.sh [output-dir]
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-"$root/build-cm"}
mkdir -p "$out"
kernel="sched mutex sync queue timer trace check"
if command -v arm-none-eabi-gcc > /dev/null 2>&1; then
  cc="arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -std=c11 -Os -Wall -Wextra -Werror -ffp-contract=off -ffunction-sections -DCR_SYSTEM_STACK_SIZE=1024"
  objs=""
  for f in $kernel; do
    $cc -I"$root/include" -I"$root/src" -c "$root/src/$f.c" -o "$out/$f.o"
    objs="$objs $out/$f.o"
  done
  $cc -I"$root/include" -I"$root/src" -c "$root/ports/cortex_m/port_cm.c" -o "$out/port_cm.o"
  $cc -I"$root/include" -c "$root/ports/cortex_m/demo.c" -o "$out/demo.o"
  $cc -nostartfiles --specs=nosys.specs -Wl,--gc-sections -T "$root/ports/cortex_m/demo.ld" \
    $objs "$out/port_cm.o" "$out/demo.o" -o "$out/demo.elf"
  arm-none-eabi-size "$out/demo.elf"
  echo "linked $out/demo.elf (not run: no hardware or emulator is used)"
else
  echo "arm-none-eabi-gcc not found: host syntax check of the port only"
  ${CC:-cc} -std=c11 -fsyntax-only -Wall -Wextra -I"$root/include" -I"$root/src" "$root/ports/cortex_m/demo.c"
  echo "the port itself uses ARM assembly and needs the cross compiler"
fi
