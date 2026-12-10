#!/usr/bin/env bash
#
# Compile checks for the files that the CMake NULL and SDL builds never touch.
#
#   sys_wind.c   Microsoft C from Visual Studio 2022
#   sys_linux.c  the MSYS2 gcc (a POSIX layer, not a real Linux libc)
#   DOS files    MinGW gcc with the DJGPP 2.05 headers
#
# Each tool is optional. A missing tool prints SKIP and does not fail the run.
# A file that does not compile prints FAIL with the first errors.
#
# Run it from Git Bash:  ./check_platform_builds.sh
#
set -u

cd "$(dirname "$0")" || exit 1
SRC=$(pwd)
TMP="${TMPDIR:-/tmp}/nwq-platform-check"
DJ="$TMP/djgpp"
STUB="$TMP/stub"
HEADERS="$DJ/include"
mkdir -p "$TMP" "$STUB"

DOS_FILES="sys_dos.c net_ipx.c net_bw.c net_comx.c net_dos.c net_ser.c"
fails=0
skips=0

pass () { echo "PASS  $1"; }
fail () { echo "FAIL  $1"; fails=$((fails + 1)); }
skip () { echo "SKIP  $1"; skips=$((skips + 1)); }

# The repo has no dosisms.h, and nine files include it. This stand-in is only
# enough to parse the DOS sources; it is not a replacement for the real file.
cat > "$STUB/dosisms.h" <<'EOF'
#ifndef DOSISMS_H
#define DOSISMS_H
#include <dpmi.h>
typedef __dpmi_regs regs_t;
extern __dpmi_regs regs;
int  dos_int86 (int vec);
int  dos_allocmem (unsigned paragraphs, unsigned *selector);
int  dos_freemem (unsigned selector);
int  dos_setvect (int vec, void (*handler)(void));
void dos_getvect (int vec, void **handler);
int  dos_lockmem (void *ptr, unsigned size);
int  dos_unlockmem (void *ptr, unsigned size);
void dos_restore (void);
#define ptr2real(p)     ((unsigned)(p))
#define real2ptr(p)     ((void *)(unsigned)(p))
#endif
EOF

# ---------------------------------------------------------------- MSVC
VSWHERE="/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
VSDIR=""
if [ -f "$VSWHERE" ]; then
	VSDIR=$("$VSWHERE" -latest -property installationPath 2>/dev/null | tr -d '\r')
fi

if [ -n "$VSDIR" ] && [ -f "$VSDIR/VC/Auxiliary/Build/vcvars32.bat" ]; then
	run_cl () {
		cat > "$TMP/msvc.cmd" <<EOF
@echo off
call "$(cygpath -w "$VSDIR/VC/Auxiliary/Build/vcvars32.bat")" >nul
cd /d $(cygpath -w "$SRC")
cl /c /nologo /W0 /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS /I. $1 /Fo"$(cygpath -w "$TMP/out.obj")"
EOF
		cmd //c "$(cygpath -w "$TMP/msvc.cmd")" > "$TMP/msvc.log" 2>&1
	}
	if run_cl sys_wind.c && ! grep -qE "error|fatal" "$TMP/msvc.log"; then
		pass "sys_wind.c (MSVC)"
	else
		fail "sys_wind.c (MSVC)"
		grep -E "error|fatal" "$TMP/msvc.log" | head -5
	fi
else
	skip "sys_wind.c (MSVC not found)"
fi

# ---------------------------------------------------------------- MSYS2 gcc
MSYS_GCC="/c/msys64/usr/bin/gcc.exe"
if [ -x "$MSYS_GCC" ]; then
	if MSYSTEM=MSYS /c/msys64/usr/bin/bash.exe -lc \
		"cd '$SRC' && gcc -std=gnu11 -fsyntax-only -I. sys_linux.c" > "$TMP/linux.log" 2>&1; then
		pass "sys_linux.c (MSYS2 gcc)"
	else
		fail "sys_linux.c (MSYS2 gcc)"
		grep -E "error|fatal" "$TMP/linux.log" | head -5
	fi
else
	skip "sys_linux.c (MSYS2 gcc not found)"
fi

# ---------------------------------------------------------------- DJGPP headers
GCC=$(command -v gcc || true)
if [ ! -f "$HEADERS/dpmi.h" ]; then
	echo "fetching the DJGPP headers into $DJ"
	mkdir -p "$DJ"
	if ! curl -fsSL --max-time 120 -o "$TMP/djdev.zip" \
		"https://ftp.delorie.com/pub/djgpp/current/v2/djdev205.zip"; then
		# the delorie server sometimes serves a certificate the local store rejects
		curl -kfsSL --max-time 120 -o "$TMP/djdev.zip" \
			"https://ftp.delorie.com/pub/djgpp/current/v2/djdev205.zip" || true
	fi
	if [ -s "$TMP/djdev.zip" ]; then
		unzip -qo "$TMP/djdev.zip" -d "$DJ" || true
	fi
fi

if [ -z "$GCC" ]; then
	for f in $DOS_FILES; do skip "$f (no gcc)"; done
elif [ ! -f "$HEADERS/dpmi.h" ]; then
	for f in $DOS_FILES; do skip "$f (no DJGPP headers)"; done
else
	# The DJGPP headers must come first: sys_dos.c needs the DJGPP mkdir and
	# signal names, not the MinGW ones.
	for f in $DOS_FILES; do
		if "$GCC" -m32 -std=gnu89 -Wno-implicit-function-declaration -fsyntax-only \
			-I. -I"$STUB" -isystem "$HEADERS" "$f" > "$TMP/$f.log" 2>&1; then
			pass "$f (DJGPP headers)"
		else
			fail "$f (DJGPP headers)"
			grep -E "error|fatal" "$TMP/$f.log" | head -5
		fi
	done
fi

echo
echo "$fails failed, $skips skipped"
[ "$fails" -eq 0 ]
