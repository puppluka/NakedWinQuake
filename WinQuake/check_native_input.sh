#!/usr/bin/env bash
#
# Drives the real mouse and keyboard against the native build and reports
# PASS or FAIL: the view turns with the pointer, it looks up and down, the
# buttons fire and hold, the wheel fires, the console, escape and forward keys
# work, and an alt-tab away from the game and back stops the mouse and the
# sound and brings the pointer back. A click on the inactive window must also
# bring the mouse and the sound back, with no shot, and the next click must
# fire. The checks run twice: in a window and in borderless fullscreen.
#
# The game window comes to the front and takes the mouse and keyboard for
# about a minute and a half. Do not type or use the mouse while it runs.
#
# The game needs an id1 folder with pak0.pak. Point QUAKE_DATA at the folder
# that holds pak0.pak, or at the folder above id1:
#
#   QUAKE_DATA="/c/Program Files (x86)/Steam/steamapps/common/Quake" \
#       ./check_native_input.sh
#
# Run it from Git Bash. A missing tool or data folder prints SKIP and does not
# fail the run.
#
#   ./check_native_input.sh              build, then run the checks
#   ./check_native_input.sh --no-build   use the last build in the temp folder
#
# With --self-test the same run starts again, and a small window takes the
# focus during the borderless fullscreen mode. The self-test passes only when
# that run reports one named focus failure and stops.
#
set -u

cd "$(dirname "$0")" || exit 1
SRC=$(pwd)
TMP="${TMPDIR:-/tmp}/nwq-input-check"
BUILD="$TMP/build"
RUN="$TMP/run"
DATA="${QUAKE_DATA:-}"
BUILD_IT=1
SELFTEST=0
skips=0

while [ $# -gt 0 ]; do
	case $1 in
	-d) [ $# -ge 2 ] || { echo "-d needs a folder" >&2; exit 2; }
		DATA=$2; shift 2 ;;
	--no-build) BUILD_IT=0; shift ;;
	--self-test) SELFTEST=1; shift ;;
	-h|--help) echo "usage: $0 [-d <id1 folder>] [--no-build] [--self-test]"; exit 0 ;;
	*) echo "unknown option: $1" >&2; exit 2 ;;
	esac
done

skip () { echo "SKIP  $1"; skips=$((skips + 1)); }

mkdir -p "$TMP"

# ---------------------------------------------------------------- tools
CMAKE=$(command -v cmake || true)
GCC=$(command -v gcc || true)
[ -n "$GCC" ] && [ -f "$GCC.exe" ] && GCC="$GCC.exe"

if [ -z "$GCC" ]; then
	skip "native input (no gcc)"
	echo
	echo "0 passed, 0 failed, $skips skipped"
	exit 0
fi

NM="${GCC%gcc.exe}nm.exe"
[ -x "$NM" ] || NM=$(command -v nm || true)
OBJDUMP="${GCC%gcc.exe}objdump.exe"
[ -x "$OBJDUMP" ] || OBJDUMP=$(command -v objdump || true)

if [ -z "$NM" ] || [ -z "$OBJDUMP" ]; then
	skip "native input (no nm or objdump)"
	echo
	echo "0 passed, 0 failed, $skips skipped"
	exit 0
fi

# ---------------------------------------------------------------- data
# The first folder that holds pak0.pak, given a folder or an id1 folder.
find_pak () {
	local d f
	for d in "$@"; do
		[ -n "$d" ] || continue
		[ -d "$d" ] || continue
		f=$(find "$d" -maxdepth 2 -iname 'pak0.pak' 2>/dev/null | head -n 1)
		if [ -n "$f" ]; then
			printf '%s\n' "$(dirname "$f")"
			return 0
		fi
	done
	return 1
}

ID1=$(find_pak "$DATA" "$SRC/id1" "$SRC/../id1" \
	"C:/Program Files (x86)/Steam/steamapps/common/Quake/id1" \
	"C:/Program Files/Steam/steamapps/common/Quake/id1" \
	"D:/Steam/steamapps/common/Quake/id1" || true)

if [ -z "$ID1" ]; then
	skip "id1 folder with pak0.pak (set QUAKE_DATA)"
	echo
	echo "0 passed, 0 failed, $skips skipped"
	exit 0
fi

# ---------------------------------------------------------------- build
EXE="$BUILD/winquake.exe"

if [ "$BUILD_IT" -eq 1 ]; then
	if [ -z "$CMAKE" ]; then
		skip "native build (no cmake)"
		echo
		echo "0 passed, 0 failed, $skips skipped"
		exit 0
	fi
	if ! "$CMAKE" -S . -B "$BUILD" -G "MinGW Makefiles" -DUSE_SDL3=OFF \
		-DCMAKE_C_COMPILER="$GCC" > "$TMP/build.log" 2>&1 ||
		! "$CMAKE" --build "$BUILD" -j 4 >> "$TMP/build.log" 2>&1; then
		echo "FAIL  native build"
		grep -E "error|Error" "$TMP/build.log" | head -5
		echo
		echo "0 passed, 1 failed, $skips skipped"
		exit 1
	fi
fi

if [ ! -f "$EXE" ]; then
	echo "FAIL  native build (no $EXE, run without --no-build)"
	echo
	echo "0 passed, 1 failed, $skips skipped"
	exit 1
fi

# ---------------------------------------------------------------- symbols
# The game globals the check reads. nm gives the address as the linker put it
# in the file, so subtract the image base to get a load-time offset.
IMAGE_BASE=$("$OBJDUMP" -p "$EXE" 2>/dev/null |
	awk '/^ImageBase/ { print $2; exit }')

if [ -z "$IMAGE_BASE" ]; then
	echo "FAIL  read the image base"
	echo
	echo "0 passed, 1 failed, $skips skipped"
	exit 1
fi

"$NM" "$EXE" > "$TMP/nm.txt" 2>/dev/null
SYMS="$TMP/symbols.txt"
: > "$SYMS"
SYMS_OK=1

add_sym () {
	local addr
	addr=$(awk -v n="_$1" '$3 == n { print $1; exit }' "$TMP/nm.txt")
	if [ -z "$addr" ]; then
		echo "FAIL  symbol $1"
		SYMS_OK=0
		return 0
	fi
	printf '%s=0x%x\n' "$1" $((0x$addr - 0x$IMAGE_BASE)) >> "$SYMS"
}

for s in cl cls key_dest in_attack in_mlook in_forward mouseactive cl_entities \
	vid_sound_quiet; do
	add_sym "$s"
done

if [ "$SYMS_OK" -ne 1 ]; then
	echo
	echo "0 passed, 1 failed, $skips skipped"
	exit 1
fi

# ---------------------------------------------------------------- offsets
# The places inside the client state and the entity the check reads. Ask the
# compiler that built the game, so a struct change shows up here and not as a
# wrong number.
cat > "$TMP/offsets.c" <<'EOF'
#include "quakedef.h"
#include <stdio.h>
#include <stddef.h>
int main (void)
{
	printf ("stats=%zu\n", offsetof (client_state_t, stats));
	printf ("viewangles=%zu\n", offsetof (client_state_t, viewangles));
	printf ("viewentity=%zu\n", offsetof (client_state_t, viewentity));
	printf ("entity_size=%zu\n", sizeof (entity_t));
	printf ("entity_origin=%zu\n", offsetof (entity_t, origin));
	return 0;
}
EOF

if ! "$GCC" -std=gnu11 -I"$SRC" -o "$TMP/offsets.exe" "$TMP/offsets.c" \
	> "$TMP/offsets.log" 2>&1 ||
	! "$TMP/offsets.exe" > "$TMP/offsets.txt"; then
	echo "FAIL  read the client state offsets"
	head -5 "$TMP/offsets.log"
	echo
	echo "0 passed, 1 failed, $skips skipped"
	exit 1
fi

if [ ! -s "$TMP/offsets.txt" ]; then
	echo "FAIL  read the client state offsets"
	echo
	echo "0 passed, 1 failed, $skips skipped"
	exit 1
fi

# ---------------------------------------------------------------- probe
if ! "$GCC" -O1 -o "$TMP/probe.exe" check_native_input.c -luser32 -lgdi32 \
	> "$TMP/probe.log" 2>&1; then
	echo "FAIL  build the input probe"
	head -5 "$TMP/probe.log"
	echo
	echo "0 passed, 1 failed, $skips skipped"
	exit 1
fi

# A clean run folder every time, so no old config.cfg changes the sensitivity.
rm -rf "$RUN"
mkdir -p "$RUN/id1"
cp "$EXE" "$RUN/winquake.exe"
for f in "$ID1"/*.[Pp][Aa][Kk]; do
	[ -f "$f" ] && cp "$f" "$RUN/id1/"
done

# The game reads this file at startup. Bind the wheel to fire, so a wheel
# notch has an effect the check can see.
printf 'bind "MWHEELUP" "+attack"\nbind "MWHEELDOWN" "+attack"\n' \
	> "$RUN/id1/config.cfg"

if [ "$SELFTEST" -eq 1 ]; then
	echo "native input self-test: a window takes the focus in borderless fullscreen, about two minutes"
	ARG=--self-test
else
	echo "native input check: windowed and borderless fullscreen, about a minute and a half"
	ARG=
fi
OUT=$("$TMP/probe.exe" $ARG "$RUN/winquake.exe" "$RUN" "$SYMS" \
	"$TMP/offsets.txt" 2>&1)
rc=$?
# the probe has its own summary; the script prints one with the skip count
OUT=$(printf '%s\n' "$OUT" | grep -v '^[0-9]* passed, [0-9]* failed')
printf '%s\n' "$OUT"

PASSED=$(printf '%s\n' "$OUT" | grep -c '^PASS  ')
FAILED=$(printf '%s\n' "$OUT" | grep -c '^FAIL  ')

# A crash or a killed window leaves no FAIL line of its own.
if [ "$rc" -ne 0 ] && [ "$FAILED" -eq 0 ]; then
	echo "FAIL  probe run (exit $rc)"
	FAILED=1
fi

echo
echo "$PASSED passed, $FAILED failed, $skips skipped"
[ "$FAILED" -eq 0 ]
