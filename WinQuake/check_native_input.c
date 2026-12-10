// check_native_input.c -- drives the real mouse and keyboard against a
// running native build and reports PASS or FAIL for each check. The checks
// run once in a window and once in borderless fullscreen.
//
// Start it from check_native_input.sh. It needs the addresses of a few game
// globals and a few struct offsets, so it can read the view angles, the
// button state, the ammo and the player position.
//
// usage: check_native_input <exe> <workdir> <symbols> <offsets>
//
// Each file has one "name=value" line. The symbols file holds hex addresses
// as "name=0x1234", the offsets file holds decimal byte offsets.
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define MAX_PAIRS	16
#define CL_AMMO		3		// STAT_AMMO
#define CL_SHELLS	6		// STAT_SHELLS
#define KBUTTON_STATE	8	// offset of .state in kbutton_t

#define SCAN_ESCAPE	0x01
#define SCAN_BACKQUOTE	0x29
#define SCAN_UPARROW	0x48

typedef struct
{
	char	name[32];
	int		value;
} pair_t;

static pair_t	syms[MAX_PAIRS];
static int		nsyms;
static pair_t	ofs[MAX_PAIRS];
static int		nofs;
static HWND		game;
static HANDLE	proc;
static DWORD	pid;
static HMODULE	base;
static int		passed, failed;

static const char	*mode = "windowed";
static int			r_cl, r_cls, r_dest, r_attack, r_mlook, r_forward;
static int			r_active, r_entities;
static int			o_stats, o_view, o_viewentity, o_entity_size, o_entity_origin;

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
	printf ("%s  %-10s %s\n", ok ? "PASS" : "FAIL", mode, name);
	fflush (stdout);
	if (ok)
		passed++;
	else
		failed++;
}

static int load_pairs (const char *path, pair_t *list, int *count, int max)
{
	FILE	*f = fopen (path, "r");
	char	line[128];

	if (!f)
		return 0;

	while (fgets (line, sizeof (line), f) && *count < max)
	{
		char	name[32];
		int		value;

		if (sscanf (line, "%31[^=]=%i", name, &value) == 2)
		{
			strncpy (list[*count].name, name, sizeof (list[0].name) - 1);
			list[*count].name[sizeof (list[0].name) - 1] = 0;
			list[*count].value = value;
			(*count)++;
		}
	}

	fclose (f);
	return *count > 0;
}

static int pair (pair_t *list, int count, const char *name)
{
	int i;

	for (i = 0; i < count; i++)
		if (!strcmp (list[i].name, name))
			return list[i].value;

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

static float read_pitch (void)
{
	return read_float (r_cl + o_view);
}

static float read_yaw (void)
{
	return read_float (r_cl + o_view + 4);
}

static int read_origin (float *origin)
{
	int		ent = read_int (r_cl + o_viewentity);
	SIZE_T	n = 0;

	if (ent < 0 || ent > 4096)
		return 0;

	return ReadProcessMemory (proc,
		(BYTE *)base + r_entities + ent * o_entity_size + o_entity_origin,
		origin, 12, &n) && n == 12;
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

	snap = CreateToolhelp32Snapshot (TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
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

	// Windows can refuse the calls above. A window that is minimized and
	// then restored takes the front on its own.
	if (GetForegroundWindow () != game)
	{
		ShowWindow (game, SW_MINIMIZE);
		pump (500);
		ShowWindow (game, SW_RESTORE);
		pump (800);
	}

	return GetForegroundWindow () == game;
}

// Wait until the game pulls the pointer back to the middle, which it does
// after every move it reads.
static void wait_center (POINT center, int ms)
{
	int i;

	for (i = 0; i < ms / 10; i++)
	{
		POINT p;

		GetCursorPos (&p);
		if (abs (p.x - center.x) < 2 && abs (p.y - center.y) < 2)
			return;
		Sleep (10);
	}
}

// One real pointer step from the middle of the picture and back.
static void move (POINT center, int dx, int dy, int count)
{
	int i;

	for (i = 0; i < count; i++)
	{
		SetCursorPos (center.x + dx, center.y + dy);
		wait_center (center, 500);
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

// One real wheel notch. A positive value is up.
static void wheel (int delta)
{
	INPUT in;

	ZeroMemory (&in, sizeof (in));
	in.type = INPUT_MOUSE;
	in.mi.dwFlags = MOUSEEVENTF_WHEEL;
	in.mi.mouseData = (DWORD)delta;
	SendInput (1, &in, sizeof (in));
}

// One wheel notch must fire one shell.
static int wheel_fires (int delta)
{
	int shells = read_int (r_cl + o_stats + CL_SHELLS * 4);

	wheel (delta);
	pump (700);
	return read_int (r_cl + o_stats + CL_SHELLS * 4) < shells;
}

// Keys go out as scan codes: the game maps keys by scan code, and an event
// that carries only a virtual key has no scan code for the game to read.
static void key_event (BYTE scan, int extended, int up)
{
	INPUT in;

	ZeroMemory (&in, sizeof (in));
	in.type = INPUT_KEYBOARD;
	in.ki.wScan = scan;
	in.ki.dwFlags = KEYEVENTF_SCANCODE;
	if (extended)
		in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
	if (up)
		in.ki.dwFlags |= KEYEVENTF_KEYUP;
	SendInput (1, &in, sizeof (in));
}

static void tap (BYTE scan, int extended)
{
	key_event (scan, extended, 0);
	pump (60);
	key_event (scan, extended, 1);
}

// A real Alt+Enter, the key the game uses for fullscreen.
static void alt_enter (void)
{
	INPUT in[4];

	ZeroMemory (in, sizeof (in));
	in[0].type = INPUT_KEYBOARD;
	in[0].ki.wVk = VK_MENU;
	in[1].type = INPUT_KEYBOARD;
	in[1].ki.wVk = VK_RETURN;
	in[2].type = INPUT_KEYBOARD;
	in[2].ki.wVk = VK_RETURN;
	in[2].ki.dwFlags = KEYEVENTF_KEYUP;
	in[3].type = INPUT_KEYBOARD;
	in[3].ki.wVk = VK_MENU;
	in[3].ki.dwFlags = KEYEVENTF_KEYUP;
	SendInput (4, in, sizeof (INPUT));
}

static int is_fullscreen (void)
{
	LONG style = GetWindowLong (game, GWL_STYLE);

	return (style & WS_POPUP) && !(style & WS_CAPTION);
}

static int set_fullscreen (int want)
{
	int i;

	for (i = 0; i < 3; i++)
	{
		if (is_fullscreen () == want)
			return 1;
		alt_enter ();
		pump (900);
	}

	return is_fullscreen () == want;
}

// True when the button at rva is down at any time in the next ms milliseconds.
static int watch_button (int rva, int ms, int want)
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

// Bring the pitch near level with real pointer moves, so the look checks have
// room before they reach the -70 and +80 stops.
static void level_view (POINT center)
{
	int i;

	for (i = 0; i < 20; i++)
	{
		float pitch = read_pitch ();

		if (fabs (pitch) < 5)
			break;

		SetCursorPos (center.x, center.y + (pitch > 0 ? -150 : 150));
		wait_center (center, 500);
	}
}

// The console key, the escape key, the forward key and the wheel, with real
// input.
static void key_checks (void)
{
	float	before[3], after[3];
	float	dx, dy, dz, dist;
	int		held;

	tap (SCAN_BACKQUOTE, 0);
	pump (500);
	check ("console key opens the console", read_int (r_dest) == 1);

	tap (SCAN_BACKQUOTE, 0);
	pump (500);
	check ("console key closes the console", read_int (r_dest) == 0);

	if (read_int (r_dest) != 0)
		return;

	tap (SCAN_ESCAPE, 0);
	pump (500);
	check ("escape opens the menu", read_int (r_dest) == 3);

	tap (SCAN_ESCAPE, 0);
	pump (500);
	check ("escape closes the menu", read_int (r_dest) == 0);

	if (read_int (r_dest) != 0)
		return;

	// hold forward for a moment and watch the player move
	if (!read_origin (before))
	{
		fail ("read the player position");
		return;
	}

	key_event (SCAN_UPARROW, 1, 0);	// bound to forward
	held = watch_button (r_forward + KBUTTON_STATE, 800, 1);
	key_event (SCAN_UPARROW, 1, 1);
	pump (400);

	if (!read_origin (after))
	{
		fail ("read the player position");
		return;
	}

	dx = after[0] - before[0];
	dy = after[1] - before[1];
	dz = after[2] - before[2];
	dist = sqrtf (dx*dx + dy*dy + dz*dz);

	printf ("info: %s forward moved %.1f units\n", mode, dist);
	fflush (stdout);

	check ("forward key reaches the game", held);
	check ("forward key moves the player", dist > 10);

	// the wheel is bound to fire in the run folder's config.cfg
	check ("wheel up fires", wheel_fires (WHEEL_DELTA));
	check ("wheel down fires", wheel_fires (-WHEEL_DELTA));
}

static int run_checks (void)
{
	POINT	center;
	RECT	cr;
	float	yaw0, yaw1, yaw2, yaw3, pitch0, pitch1, pitch2;
	int		shells0, shells1, shells2, ammo0, ammo1, held, released;

	// do not move the pointer or click while another program is in front
	if (!force_foreground () || GetForegroundWindow () != game)
	{
		fail ("game window in front");
		return 0;
	}

	check ("game window in front", 1);
	check ("mouse grabbed", read_int (r_active) == 1);
	check ("mouse look on", (read_int (r_mlook + KBUTTON_STATE) & 1) == 1);

	GetClientRect (game, &cr);
	center.x = cr.right / 2;
	center.y = cr.bottom / 2;
	ClientToScreen (game, &center);

	// The pointer can be far from the middle, and then the first measured
	// step would not be 150 pixels. Move it in first and let the game settle.
	SetCursorPos (center.x, center.y);
	pump (300);

	level_view (center);

	yaw0 = read_yaw ();
	pitch0 = read_pitch ();

	// turn right: the view yaw must go down
	move (center, 150, 0, 5);
	yaw1 = read_yaw ();
	check ("yaw turns right with the pointer", yaw1 - yaw0 < -25 && yaw1 - yaw0 > -80);

	// and back to where it started
	move (center, -150, 0, 5);
	yaw2 = read_yaw ();
	check ("yaw comes back", fabs (yaw2 - yaw0) < 20);

	// look down: pitch must go up
	move (center, 0, 150, 5);
	pitch1 = read_pitch ();
	check ("pitch looks down", pitch1 - pitch0 > 25 && pitch1 - pitch0 < 80);

	// and up past the horizon
	move (center, 0, -150, 10);
	pitch2 = read_pitch ();
	yaw3 = read_yaw ();
	check ("pitch looks up", pitch2 - pitch0 < -25 && pitch2 - pitch0 > -80);
	check ("yaw stays put while looking", fabs (yaw3 - yaw2) < 20);

	printf ("info: %s yaw %.2f %.2f %.2f %.2f, pitch %.2f %.2f %.2f\n", mode,
		yaw0, yaw1, yaw2, yaw3, pitch0, pitch1, pitch2);
	fflush (stdout);

	// one real click must fire one shell
	shells0 = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo0 = read_int (r_cl + o_stats + CL_AMMO * 4);

	mouse (MOUSEEVENTF_LEFTDOWN);
	held = watch_button (r_attack + KBUTTON_STATE, 80, 1);
	mouse (MOUSEEVENTF_LEFTUP);
	released = watch_button (r_attack + KBUTTON_STATE, 500, 0);
	pump (800);

	shells1 = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo1 = read_int (r_cl + o_stats + CL_AMMO * 4);

	check ("click reaches the game", held && released);
	check ("click fires", shells1 < shells0 || ammo1 < ammo0);

	// a held button must keep firing
	mouse (MOUSEEVENTF_LEFTDOWN);
	held = watch_button (r_attack + KBUTTON_STATE, 2500, 1);
	mouse (MOUSEEVENTF_LEFTUP);
	released = watch_button (r_attack + KBUTTON_STATE, 500, 0);
	pump (600);

	shells2 = read_int (r_cl + o_stats + CL_SHELLS * 4);

	check ("held button stays down", held);
	check ("button release reaches the game", released);
	check ("holding keeps firing", shells2 <= shells1 - 2);

	key_checks ();

	return 1;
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
	int					i, settled = 0;
	float				yaw0;

	if (argc < 5)
	{
		printf ("usage: %s <exe> <workdir> <symbols> <offsets>\n", argv[0]);
		return 2;
	}

	if (!load_pairs (argv[3], syms, &nsyms, MAX_PAIRS) ||
		!load_pairs (argv[4], ofs, &nofs, MAX_PAIRS))
	{
		fail ("symbols and offsets files");
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	r_cl = pair (syms, nsyms, "cl");
	r_cls = pair (syms, nsyms, "cls");
	r_dest = pair (syms, nsyms, "key_dest");
	r_attack = pair (syms, nsyms, "in_attack");
	r_mlook = pair (syms, nsyms, "in_mlook");
	r_forward = pair (syms, nsyms, "in_forward");
	r_active = pair (syms, nsyms, "mouseactive");
	r_entities = pair (syms, nsyms, "cl_entities");

	o_stats = pair (ofs, nofs, "stats");
	o_view = pair (ofs, nofs, "viewangles");
	o_viewentity = pair (ofs, nofs, "viewentity");
	o_entity_size = pair (ofs, nofs, "entity_size");
	o_entity_origin = pair (ofs, nofs, "entity_origin");

	if (r_cl < 0 || r_cls < 0 || r_dest < 0 || r_attack < 0 || r_mlook < 0 ||
		r_forward < 0 || r_active < 0 || r_entities < 0 ||
		o_stats < 0 || o_view < 0 || o_viewentity < 0 ||
		o_entity_size <= 0 || o_entity_origin < 0)
	{
		fail ("symbols and offsets found");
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

	// the snapshot can come back empty while the game is still starting
	for (i = 0; i < 20 && !base; i++)
	{
		base = module_base ();
		if (!base)
			Sleep (100);
	}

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
	yaw0 = read_yaw ();
	for (i = 0; i < 40 && !settled; i++)
	{
		pump (500);
		if (fabs (read_yaw () - yaw0) < 0.01 && read_int (r_cls) == 2 &&
			read_int (r_dest) == 0)
			settled = 1;
		yaw0 = read_yaw ();
	}

	if (!settled)
	{
		fail ("map ready (world still)");
		close_game ();
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	pass ("map ready (world still)");

	mode = "windowed";
	if (run_checks ())
	{
		// the same checks again in borderless fullscreen
		mode = "fullscreen";
		if (set_fullscreen (1))
		{
			pass ("switched to borderless fullscreen");
			pump (1200);
			run_checks ();
		}
		else
			fail ("switch to borderless fullscreen");
	}

	close_game ();

	printf ("%d passed, %d failed\n", passed, failed);
	return failed ? 1 : 0;
}
