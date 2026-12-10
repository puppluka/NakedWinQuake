#!/usr/bin/env bash
#
# Compile checks for the files that the CMake NULL and SDL builds never touch.
#
#   Windows files  Microsoft C from Visual Studio 2022
#   sys_linux.c    the MSYS2 gcc (a POSIX layer, not a real Linux libc)
#   DOS files      MinGW gcc with the DJGPP 2.05 headers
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
HEADERS="$DJ/include"
mkdir -p "$TMP"

# Every C file in DOS_SOURCES. Most include dosisms.h, so a broken header shows
# up here.
DOS_FILES="cd_audio.c dos_v2.c in_dos.c mplib.c mplpc.c net_bw.c net_comx.c
	net_dos.c net_ipx.c net_mp.c net_ser.c snd_dos.c snd_gus.c sys_dos.c
	vid_dos.c vid_ext.c vid_vga.c vregset.c"

# The Windows C files: WIN_SOURCES, plus sys_wind.c, which the build no longer
# uses.
WIN_FILES="cd_win.c conproc.c in_win.c net_udp.c net_win.c net_wins.c net_wipx.c
	snd_win.c sys_win.c sys_wind.c vid_windib.c"
fails=0
skips=0

pass () { echo "PASS  $1"; }
fail () { echo "FAIL  $1"; fails=$((fails + 1)); }
skip () { echo "SKIP  $1"; skips=$((skips + 1)); }

# Run one compiler command, then print the result and the first errors.
check () {
	local name=$1 log=$2
	shift 2
	if "$@" > "$log" 2>&1; then
		pass "$name"
	else
		fail "$name"
		grep -E "error|fatal" "$log" | head -5
	fi
}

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
	p="${VSWHERE:-}"
	[ -n "$p" ] && [ -f "$p" ] && { printf '%s\n' "$p"; return 0; }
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
		done | sort -t/ -k5,5V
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
	# %1 is the source file. cl can print errors and still exit 0, so the log
	# decides the result as well.
	cat > "$TMP/msvc.cmd" <<EOF
@echo off
call "$(cygpath -w "$VCVARS")" >nul
cd /d $(cygpath -w "$SRC")
cl /c /nologo /W0 /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS /I. %1 /Fo"$(cygpath -w "$TMP/out.obj")"
EOF
	run_cl () {
		cmd //c "$(cygpath -w "$TMP/msvc.cmd")" "$1" \
			> "$TMP/$1.msvc.log" 2>&1 || return 1
		! grep -qE "error|fatal" "$TMP/$1.msvc.log"
	}
	for f in $WIN_FILES; do
		if run_cl "$f" "$TMP/$f.msvc.log"; then
			pass "$f (MSVC)"
		else
			fail "$f (MSVC)"
			grep -E "error|fatal" "$TMP/$f.msvc.log" | head -5
		fi
	done
elif [ -n "$VCVARS" ]; then
	for f in $WIN_FILES; do skip "$f (no cygpath)"; done
else
	for f in $WIN_FILES; do skip "$f (MSVC not found)"; done
fi

# vid_win.c draws with the SciTech MGL library, whose headers are not in the
# repo, so it cannot compile here.
skip "vid_win.c (needs the MGL SDK)"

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
	# A shell from MSYS2 itself has gcc and bash in /usr/bin. Git Bash sets
	# MSYSTEM to MINGW64, so only the MSYS2 shell passes this test.
	if [ "${MSYSTEM:-}" = MSYS ] && [ -x /usr/bin/gcc.exe ] && [ -x /usr/bin/bash.exe ]; then
		printf '%s\n' /usr/bin/gcc.exe
		return 0
	fi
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
	check "sys_linux.c (MSYS2 gcc)" "$TMP/linux.log" env MSYSTEM=MSYS "$MSYS_BASH" -lc \
		'cd "$1" && gcc -std=gnu11 -fsyntax-only -I. sys_linux.c' bash "$MSYS_SRC"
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
		check "$f (DJGPP headers)" "$TMP/$f.log" \
			"$GCC" -m32 -std=gnu89 -Wno-implicit-function-declaration -fsyntax-only \
			-I. -isystem "$HEADERS" "$f"
	done
fi

# sys_wina.S is x86 assembly for the GNU assembler, which comes with MinGW.
if [ -z "$GCC" ]; then
	skip "sys_wina.S (no gcc)"
elif "$GCC" -c -o "$TMP/sys_wina.o" sys_wina.S > "$TMP/sys_wina.S.log" 2>&1; then
	pass "sys_wina.S (MinGW as)"
else
	fail "sys_wina.S (MinGW as)"
	head -5 "$TMP/sys_wina.S.log"
fi


# The native build must also link as a whole: a missing symbol or a wrong
# subsystem only shows up here.
CMAKE=$(command -v cmake || true)
NATIVE_CC=$GCC
[ -f "$NATIVE_CC.exe" ] && NATIVE_CC="$NATIVE_CC.exe"
link_native () {
	rm -rf "$TMP/app"
	"$CMAKE" -S . -B "$TMP/app" -G "MinGW Makefiles" -DUSE_SDL3=OFF \
		-DCMAKE_C_COMPILER="$NATIVE_CC" &&
	"$CMAKE" --build "$TMP/app" -j 4
}

if [ -z "$CMAKE" ]; then
	skip "native link (no cmake)"
elif [ -z "$GCC" ]; then
	skip "native link (no gcc)"
else
	check "native link (MinGW, no SDL)" "$TMP/native.log" link_native
fi

echo
echo "$fails failed, $skips skipped"
[ "$fails" -eq 0 ]
