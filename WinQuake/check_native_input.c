// check_native_input.c -- drives the real mouse against a running native
// build and reports PASS or FAIL for each input check.
//
// Start it from check_native_input.sh. It needs the addresses of a few game
// globals, so it can read the view angles, the button state and the ammo.
//
// usage: check_native_input <exe> <workdir> <symbols> <stats off> <view off>
//
// The symbols file has one "name=hex rva" line per global.
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define MAX_SYMS	16
#define CL_AMMO		3		// STAT_AMMO
#define CL_SHELLS	6		// STAT_SHELLS
#define KBUTTON_STATE	8	// offset of .state in kbutton_t

typedef struct
{
	char	name[32];
	int		rva;
} sym_t;

static sym_t	syms[MAX_SYMS];
static int		nsyms;
static HWND		game;
static HANDLE	proc;
static DWORD	pid;
static HMODULE	base;
static int		passed, failed;

static void pass (const char *name)
{
	printf ("PASS  %s\n", name);
	fflush (stdout);
	passed++;
}

static void fail (const char *name)
{
	printf ("FAIL  %s\n", name);
	fflush (stdout);
	failed++;
}

static void check (const char *name, int ok)
{
	if (ok)
		pass (name);
	else
		fail (name);
}

static int load_symbols (const char *path)
{
	FILE	*f = fopen (path, "r");
	char	line[128];

	if (!f)
		return 0;

	while (fgets (line, sizeof (line), f) && nsyms < MAX_SYMS)
	{
		char	name[32];
		unsigned rva;

		if (sscanf (line, "%31[^=]=%x", name, &rva) == 2)
		{
			strncpy (syms[nsyms].name, name, sizeof (syms[nsyms].name) - 1);
			syms[nsyms].name[sizeof (syms[nsyms].name) - 1] = 0;
			syms[nsyms].rva = (int)rva;
			nsyms++;
		}
	}

	fclose (f);
	return nsyms > 0;
}

static int sym (const char *name)
{
	int i;

	for (i = 0; i < nsyms; i++)
		if (!strcmp (syms[i].name, name))
			return syms[i].rva;

	return -1;
}

static int read_int (int rva)
{
	int		v = 0;
	SIZE_T	n = 0;

	if (rva < 0 || !ReadProcessMemory (proc, (BYTE *)base + rva, &v, 4, &n) || n != 4)
		return -999999;
	return v;
}

static float read_float (int rva)
{
	float	v = 0;
	SIZE_T	n = 0;

	if (rva < 0 || !ReadProcessMemory (proc, (BYTE *)base + rva, &v, 4, &n) || n != 4)
		return -999999;
	return v;
}

static void pump (int ms)
{
	DWORD start = GetTickCount ();

	while (GetTickCount () - start < (DWORD)ms)
	{
		MSG msg;
		while (PeekMessage (&msg, NULL, 0, 0, PM_REMOVE))
		{
			TranslateMessage (&msg);
			DispatchMessage (&msg);
		}
		Sleep (10);
	}
}

static HMODULE module_base (void)
{
	HANDLE			snap;
	MODULEENTRY32	me;
	HMODULE			b = NULL;

	snap = CreateToolhelp32Snapshot (TH32CS_SNAPMODULE, pid);
	if (snap == INVALID_HANDLE_VALUE)
		return NULL;

	me.dwSize = sizeof (me);
	if (Module32First (snap, &me))
		b = (HMODULE)me.modBaseAddr;

	CloseHandle (snap);
	return b;
}

static int force_foreground (void)
{
	int		try;

	for (try = 0; try < 3; try++)
	{
		HWND	fg = GetForegroundWindow ();
		DWORD	ft, mt;

		if (fg == game)
			return 1;

		ft = GetWindowThreadProcessId (fg, NULL);
		mt = GetCurrentThreadId ();

		AttachThreadInput (mt, ft, TRUE);
		BringWindowToTop (game);
		SetForegroundWindow (game);
		SetActiveWindow (game);
		SetFocus (game);
		AttachThreadInput (mt, ft, FALSE);
		pump (400);
	}

	return GetForegroundWindow () == game;
}

// One real pointer step from the middle of the picture and back.
static void move (POINT center, int dx, int dy, int count)
{
	int i;

	for (i = 0; i < count; i++)
	{
		SetCursorPos (center.x + dx, center.y + dy);
		pump (110);
	}
}

static void mouse (DWORD flags)
{
	INPUT in;

	ZeroMemory (&in, sizeof (in));
	in.type = INPUT_MOUSE;
	in.mi.dwFlags = flags;
	SendInput (1, &in, sizeof (in));
}

// True when the attack button is down at any time in the next ms milliseconds.
static int watch_attack (int rva, int ms, int want)
{
	DWORD	start = GetTickCount ();
	int		seen = 0;

	while (GetTickCount () - start < (DWORD)ms)
	{
		if ((read_int (rva) & 1) == want)
			seen = 1;
		Sleep (10);
	}

	return seen;
}

// Close the game and make sure it is gone, so the next run starts clean.
static void close_game (void)
{
	PostMessageA (game, WM_CLOSE, 0, 0);
	if (WaitForSingleObject (proc, 5000) != WAIT_OBJECT_0)
		TerminateProcess (proc, 1);
}

int main (int argc, char **argv)
{
	STARTUPINFOA		si;
	PROCESS_INFORMATION	pi;
	char				cmd[512];
	POINT				center;
	RECT				cr;
	int					i, settled = 0, s_stats, s_view;
	int					r_cl, r_cls, r_dest, r_attack, r_mlook, r_active;
	int					r_mx, r_my;
	float				yaw0, yaw1, yaw2, yaw3, pitch0, pitch1, pitch2;
	int					shells0, shells1, shells2, ammo0, ammo1;
	int					held, released;

	if (argc < 6)
	{
		printf ("usage: %s <exe> <workdir> <symbols> <stats off> <view off>\n", argv[0]);
		return 2;
	}

	s_stats = atoi (argv[4]);
	s_view = atoi (argv[5]);

	if (s_stats <= 0 || s_view <= 0)
	{
		fail ("client state offsets");
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	if (!load_symbols (argv[3]))
	{
		fail ("symbols file");
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	r_cl = sym ("cl");
	r_cls = sym ("cls");
	r_dest = sym ("key_dest");
	r_attack = sym ("in_attack");
	r_mlook = sym ("in_mlook");
	r_active = sym ("mouseactive");
	r_mx = sym ("mouse_x");
	r_my = sym ("mouse_y");

	if (r_cl < 0 || r_cls < 0 || r_dest < 0 || r_attack < 0 ||
		r_mlook < 0 || r_active < 0 || r_mx < 0 || r_my < 0)
	{
		fail ("symbols found");
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	snprintf (cmd, sizeof (cmd), "\"%s\" -scale 3 +map e1m1", argv[1]);
	ZeroMemory (&si, sizeof (si)); si.cb = sizeof (si);
	ZeroMemory (&pi, sizeof (pi));

	if (!CreateProcessA (NULL, cmd, NULL, NULL, FALSE, 0, NULL, argv[2], &si, &pi))
	{
		printf ("FAIL  start the game (error %lu)\n", GetLastError ());
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	proc = pi.hProcess;
	pid = pi.dwProcessId;

	for (i = 0; i < 200 && !game; i++)
	{
		game = FindWindowA ("WinQuake", NULL);
		if (game && IsWindowVisible (game))
			break;
		game = NULL;
		Sleep (100);
	}

	if (!game)
	{
		fail ("game window");
		TerminateProcess (proc, 1);
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	base = module_base ();
	if (!base)
	{
		fail ("game memory");
		close_game ();
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	pump (3000);
	if (!force_foreground ())
	{
		fail ("game window in front (close other windows and try again)");
		close_game ();
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	// wait for the map: the start demo may still be playing, and a moving
	// world makes every check below meaningless
	yaw0 = read_float (r_cl + s_view + 4);
	for (i = 0; i < 40 && !settled; i++)
	{
		float	next;

		pump (500);
		next = read_float (r_cl + s_view + 4);
		if (fabs (next - yaw0) < 0.01 && read_int (r_cls) == 2 &&
			read_int (r_dest) == 0)
			settled = 1;
		yaw0 = next;
	}

	if (!settled)
	{
		fail ("map ready (world still)");
		close_game ();
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	pass ("map ready (world still)");

	// the window can lose the front again while the map loads
	if (!force_foreground ())
	{
		fail ("game window in front");
		close_game ();
		printf ("%d passed, %d failed\n", passed, failed);
		return 1;
	}

	check ("game window in front", GetForegroundWindow () == game);
	check ("mouse grabbed", read_int (r_active) == 1);
	check ("mouse look on", (read_int (r_mlook + KBUTTON_STATE) & 1) == 1);

	GetClientRect (game, &cr);
	center.x = cr.right / 2;
	center.y = cr.bottom / 2;
	ClientToScreen (game, &center);

	yaw0 = read_float (r_cl + s_view + 4);
	pitch0 = read_float (r_cl + s_view);

	// turn right: the view yaw must go down
	move (center, 150, 0, 5);
	yaw1 = read_float (r_cl + s_view + 4);
	check ("yaw turns right with the pointer", yaw1 - yaw0 < -25 && yaw1 - yaw0 > -80);

	// and back to where it started
	move (center, -150, 0, 5);
	yaw2 = read_float (r_cl + s_view + 4);
	check ("yaw comes back", fabs (yaw2 - yaw0) < 20);

	// look down: pitch must go up
	move (center, 0, 150, 5);
	pitch1 = read_float (r_cl + s_view);
	check ("pitch looks down", pitch1 - pitch0 > 25 && pitch1 - pitch0 < 80);

	// and up past the horizon
	move (center, 0, -150, 10);
	pitch2 = read_float (r_cl + s_view);
	yaw3 = read_float (r_cl + s_view + 4);
	check ("pitch looks up", pitch2 - pitch0 < -25 && pitch2 - pitch0 > -80);
	check ("yaw stays put while looking", fabs (yaw3 - yaw2) < 20);

	// one real click must fire one shell
	shells0 = read_int (r_cl + s_stats + CL_SHELLS * 4);
	ammo0 = read_int (r_cl + s_stats + CL_AMMO * 4);

	mouse (MOUSEEVENTF_LEFTDOWN);
	held = watch_attack (r_attack + KBUTTON_STATE, 80, 1);
	mouse (MOUSEEVENTF_LEFTUP);
	released = watch_attack (r_attack + KBUTTON_STATE, 500, 0);
	pump (800);

	shells1 = read_int (r_cl + s_stats + CL_SHELLS * 4);
	ammo1 = read_int (r_cl + s_stats + CL_AMMO * 4);

	check ("click reaches the game", held && released);
	check ("click fires", shells1 < shells0 || ammo1 < ammo0);

	// a held button must keep firing
	mouse (MOUSEEVENTF_LEFTDOWN);
	held = watch_attack (r_attack + KBUTTON_STATE, 2500, 1);
	mouse (MOUSEEVENTF_LEFTUP);
	released = watch_attack (r_attack + KBUTTON_STATE, 500, 0);
	pump (600);

	shells2 = read_int (r_cl + s_stats + CL_SHELLS * 4);

	check ("held button stays down", held);
	check ("button release reaches the game", released);
	check ("holding keeps firing", shells2 <= shells1 - 2);

	close_game ();

	printf ("%d passed, %d failed\n", passed, failed);
	return failed ? 1 : 0;
}
