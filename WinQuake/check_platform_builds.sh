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
# The script looks for Visual Studio and MSYS2 itself. To point it at one, set
# VSWHERE, VSINSTALLDIR, MSYS2_ROOT or MSYS2_GCC.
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
# A Windows path works in the cmd file as it is, but not in a bash test, so
# turn it into a POSIX path first. cygpath is part of Git Bash.
posix_path () {
	case $1 in
	[A-Za-z]:*) cygpath -u "$1" 2>/dev/null || printf '%s\n' "$1" ;;
	*) printf '%s\n' "$1" ;;
	esac
}

# Git Bash does not list the drive mounts in its root, so a search of / misses
# C:, D: and the rest. Try each letter instead.
drives () {
	local d
	for d in {a..z}; do
		[ -d "/$d" ] && printf '%s\n' "/$d"
	done
}

# vswhere.exe sits in the Visual Studio Installer folder. That folder can be on
# any drive, and the program is sometimes on the PATH.
find_vswhere () {
	local p drv
	for p in "${VSWHERE:-}" \
		/c/Program\ Files\ \(x86\)/Microsoft\ Visual\ Studio/Installer/vswhere.exe \
		/c/Program\ Files/Microsoft\ Visual\ Studio/Installer/vswhere.exe; do
		[ -n "$p" ] && [ -f "$p" ] && { printf '%s\n' "$p"; return 0; }
	done
	for drv in $(drives); do
		for p in "$drv"/Program\ Files*/Microsoft\ Visual\ Studio/Installer/vswhere.exe; do
			[ -f "$p" ] && { printf '%s\n' "$p"; return 0; }
		done
	done
	p=$(command -v vswhere.exe 2>/dev/null || command -v vswhere 2>/dev/null || true)
	[ -n "$p" ] && { printf '%s\n' "$p"; return 0; }
	return 1
}

# The vcvars32.bat of a Visual Studio install, found without vswhere.exe. The
# explicit install comes first. Otherwise take the newest version, so 2022 wins
# over 2019, and a Build Tools install counts too.
find_vcvars () {
	local p list drv
	p="$(posix_path "${VSINSTALLDIR:-}")/VC/Auxiliary/Build/vcvars32.bat"
	[ -f "$p" ] && { printf '%s\n' "$p"; return 0; }
	# The fifth path part is the version, for example .../2022/Community/...
	list=$(
		for drv in $(drives); do
			for p in "$drv"/Program\ Files*/Microsoft\ Visual\ Studio/*/VC/Auxiliary/Build/vcvars32.bat \
				"$drv"/Program\ Files*/Microsoft\ Visual\ Studio/*/*/VC/Auxiliary/Build/vcvars32.bat; do
				[ -f "$p" ] && printf '%s\n' "$p"
			done
		done | sort -t/ -k5,5V -k1,1
	)
	[ -n "$list" ] || return 1
	printf '%s\n' "$list" | tail -n 1
}

VCVARS=""
VSWHERE_EXE=$(find_vswhere || true)
if [ -n "$VSWHERE_EXE" ]; then
	# -products * also finds a Build Tools install, which is not a full
	# Visual Studio product.
	VSDIR=$(posix_path "$("$VSWHERE_EXE" -latest -products '*' -property installationPath 2>/dev/null | tr -d '\r')")
	if [ -n "$VSDIR" ] && [ -f "$VSDIR/VC/Auxiliary/Build/vcvars32.bat" ]; then
		VCVARS="$VSDIR/VC/Auxiliary/Build/vcvars32.bat"
	fi
fi
[ -z "$VCVARS" ] && VCVARS=$(find_vcvars || true)

# The cmd file needs the Windows form of each path, which only cygpath gives.
HAVE_CYGPATH=0
command -v cygpath >/dev/null 2>&1 && HAVE_CYGPATH=1

if [ -n "$VCVARS" ] && [ "$HAVE_CYGPATH" -eq 1 ]; then
	run_cl () {
		cat > "$TMP/msvc.cmd" <<EOF
@echo off
		call "$(cygpath -w "$VCVARS")" >nul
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
elif [ -n "$VCVARS" ]; then
	skip "sys_wind.c (no cygpath)"
else
	skip "sys_wind.c (MSVC not found)"
fi

# ---------------------------------------------------------------- MSYS2 gcc
# MSYS2 has its own root, which can be on any drive too. MSYS2_ROOT can name it.
# Otherwise look in the usual places, in a running MSYS2 shell, and on the PATH.
find_msys_gcc () {
	local p drv
	for p in "${MSYS2_GCC:-}" "${MSYS2_ROOT:+${MSYS2_ROOT%/}/usr/bin/gcc.exe}" \
		"${MSYS2_HOME:+${MSYS2_HOME%/}/usr/bin/gcc.exe}"; do
		[ -n "$p" ] && [ -x "$p" ] && { printf '%s\n' "$p"; return 0; }
	done
	for drv in $(drives); do
		for p in "$drv"/msys64/usr/bin/gcc.exe "$drv"/msys32/usr/bin/gcc.exe \
			"$drv"/msys2/usr/bin/gcc.exe "$drv"/msys/usr/bin/gcc.exe; do
			[ -x "$p" ] && { printf '%s\n' "$p"; return 0; }
		done
	done
	if [ -n "${MSYSTEM:-}" ] && [ -x /usr/bin/gcc.exe ] && [ -x /usr/bin/bash.exe ]; then
		printf '%s\n' /usr/bin/gcc.exe
		return 0
	fi
	p=$(command -v gcc 2>/dev/null || true)
	case $p in
	*/usr/bin/gcc.exe) [ -x "${p%gcc.exe}bash.exe" ] && { printf '%s\n' "$p"; return 0; } ;;
	esac
	return 1
}

MSYS_GCC=$(find_msys_gcc || true)
MSYS_BASH=""
[ -n "$MSYS_GCC" ] && MSYS_BASH="${MSYS_GCC%gcc.exe}bash.exe"

# MSYS2 has its own mounts, so a Git Bash path such as /tmp points elsewhere in
# it. Give it a Windows path as an argument: a login MSYS2 shell drops variables
# whose names start with MSYS_.
MSYS_SRC=$(cygpath -m "$SRC" 2>/dev/null || printf '%s\n' "$SRC")

if [ -x "$MSYS_GCC" ] && [ -x "$MSYS_BASH" ]; then
	if MSYSTEM=MSYS "$MSYS_BASH" -lc \
		'cd "$1" && gcc -std=gnu11 -fsyntax-only -I. sys_linux.c' bash "$MSYS_SRC" \
		> "$TMP/linux.log" 2>&1; then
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
