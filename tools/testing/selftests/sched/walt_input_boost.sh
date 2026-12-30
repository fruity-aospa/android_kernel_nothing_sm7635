#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run from a kernel checkout. Exercise WALT vote logic with host-side callbacks.
set -eu
cd "$(dirname "$0")/../../../.."
tmp=$(mktemp -d)
trap 'rm "$tmp/test.c"; if test -e "$tmp/test"; then rm "$tmp/test"; fi; rmdir "$tmp"' EXIT
src=kernel/sched/walt/boost.c
{
	sed -n '/^#define NO_BOOST /,/^#define MAX_NUM_BOOST_TYPE /p' include/linux/sched/walt.h
	sed -n '/^static int input_boost_type;/p' "$src"
	cat <<'EOF'
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#define unlikely(x) (x)
#define mutex_lock(x) ((void)0)
#define mutex_unlock(x) ((void)0)
#define pr_err_ratelimited(...) ((void)0)
#define trace_sched_set_boost(x) ((void)0)
#define set_boost_policy(x) ((void)0)
static unsigned int sched_boost_type, sysctl_sched_boost;
static bool walt_disabled;
static int entries, exits;
static void enter(void) { entries++; }
static void leave(void) { exits++; }
static struct { int refcount; void (*enter)(void); void (*exit)(void); }
sched_boosts[MAX_NUM_BOOST_TYPE];
EOF
	sed -n '/^static bool verify_boost_params/,/^}/p; /^#define SCHED_BOOST_START/,/^EXPORT_SYMBOL_GPL(sched_set_boost)/ { /^EXPORT_SYMBOL_GPL/!p; }' "$src"
	cat <<'EOF'
int main(void)
{
	for (int i = 0; i < MAX_NUM_BOOST_TYPE; i++) {
		sched_boosts[i].enter = enter;
		sched_boosts[i].exit = leave;
	}
	assert(!sched_set_boost(2));
	walt_set_input_boost(1);
	assert(sched_boost_type == 1);
	walt_set_input_boost(1);
	assert(entries == 2 && exits == 2);
	walt_set_input_boost(3);
	assert(sched_boost_type == 2);
	walt_set_input_boost(0);
	assert(sched_boost_type == 2);
	walt_set_input_boost(2);
	assert(!sched_set_boost(-2));
	assert(sched_boost_type == 2);
	walt_set_input_boost(0);
	assert(sched_boost_type == 0);
	walt_set_input_boost(1);
	assert(!sched_set_boost(0));
	assert(!sched_set_boost(1));
	walt_set_input_boost(0);
	assert(sched_boost_type == 1);
	assert(!sched_set_boost(-1));
	assert(sched_boost_type == 0);
	walt_set_input_boost(4);
	walt_set_input_boost(5);
	assert(sysctl_sched_boost == 0);
	assert(sched_set_boost(-5) == -EINVAL);
	assert(entries == exits);
	return 0;
}
EOF
} > "$tmp/test.c"
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror "$tmp/test.c" -o "$tmp/test"
"$tmp/test"
