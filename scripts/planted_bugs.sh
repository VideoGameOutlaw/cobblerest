#!/bin/sh
# Plants realistic kernel bugs one at a time and checks that the test suite
# catches each of them. Usage: sh scripts/planted_bugs.sh [scratch-dir]
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-"${TMPDIR:-/tmp}/cobblerest-planted"}
cc=${CC:-cc}
flags="-std=c11 -O1 -ffp-contract=off -w ${CFLAGS:-}"
inc="-I$root/include -I$root/src -I$root/src/sim"
rm -rf "$work"
mkdir -p "$work/base"
for f in "$root"/src/*.c "$root"/src/sim/*.c "$root"/tests/*.c; do
  $cc $flags $inc -c "$f" -o "$work/base/$(basename "$f" .c).o"
done

caught=0
total=0
plant() {
  name=$1 file=$2 from=$3 to=$4
  total=$((total + 1))
  dir="$work/bug$total"
  mkdir -p "$dir"
  b=$(basename "$file" .c)
  FROM="$from" TO="$to" perl -0pe 's/\Q$ENV{FROM}\E/$ENV{TO}/' "$root/$file" > "$dir/$b.c"
  if cmp -s "$root/$file" "$dir/$b.c"; then
    echo "planted bug $total ($name): anchor not found in $file"
    exit 2
  fi
  $cc $flags $inc -c "$dir/$b.c" -o "$dir/$b.o"
  objs=""
  for o in "$work"/base/*.o; do
    [ "$(basename "$o")" = "$b.o" ] || objs="$objs $o"
  done
  $cc $flags $objs "$dir/$b.o" -o "$dir/tests"
  if [ "$(uname)" = Darwin ] && command -v codesign > /dev/null 2>&1; then
    codesign -s - -f "$dir/tests" 2> /dev/null || true
  fi
  if "$dir/tests" "$root" > "$dir/log" 2>&1; then
    echo "planted bug $total ($name): NOT caught"
  else
    caught=$((caught + 1))
    first=$(grep -m1 '^FAIL' "$dir/log" | cut -c1-150)
    echo "planted bug $total ($name): caught -- $first"
  fi
}

plant "inheritance not propagated transitively" src/mutex.c \
  "t = (t->state == CR_TASK_BLOCKED && t->wait_mutex) ? t->wait_mutex->owner : NULL;" \
  "t = NULL;"
plant "priority dropped to base on release while another mutex is still held" src/mutex.c \
  "    cr__prio_update(cur);" \
  "    cr__set_prio(cur, cur->base_prio);"
plant "waiters queued FIFO instead of by priority" src/sched.c \
  "while (n != &wl->head && CR_LINK_TASK(n)->prio <= t->prio)" \
  "while (n != &wl->head)"
plant "tick distance off by one when the deadline wraps past zero" src/sched.c \
  "return (cr_tick)(deadline - now);" \
  "return deadline >= now ? deadline - now : deadline + (0xFFFFFFFFu - now);"
plant "time slice not reset when a preempted task resumes" src/sched.c \
  "next->slice_left = cr__k.cfg.time_slice; /* fresh slice on every switch-in */" \
  ""
plant "mutex waiter timing out keeps donating its priority" src/sched.c \
  "cr__prio_update(m->owner); /* the waiter that left may have been the donor */" \
  "(void)m;"
plant "event bits cleared before later waiters were checked" src/sync.c \
  "                clear |= t->ev_bits;" \
  "                e->bits &= ~t->ev_bits;"
plant "queue receive does not admit a blocked sender" src/queue.c \
  "            put(q, s->xfer);
            cr__wake(s, CR_OK);" \
  "            (void)s;"
plant "ceiling checked only while the mutex is free" src/mutex.c \
  "if (m->protocol == CR_MUTEX_CEILING && cur->base_prio < m->ceiling) {" \
  "if (!m->owner && m->protocol == CR_MUTEX_CEILING && cur->base_prio < m->ceiling) {"
plant "timeout longer than half the tick range not clamped" src/sched.c \
  "timeout = CR_MAX_TIMEOUT;" \
  "(void)wl;"

echo "$caught of $total planted bugs caught"
[ "$caught" -eq "$total" ]
