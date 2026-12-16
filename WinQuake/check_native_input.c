// check_native_input.c -- drives the real mouse and keyboard against a
// running native build and reports PASS or FAIL for each check. The checks
// run once in a window and once in borderless fullscreen, and they include an
// alt-tab away from the game and back. The windowed run also drags the title
// bar, clicks it, resizes from the border and clicks the minimize button with
// the real pointer. The setup for those steps is retried once when another
// window takes the focus, and the log says why it failed. Three more runs
// close the game while the mouse is grabbed: the close box, the caption menu
// Close and Alt+F4. Each close must give the pointer back and save the config.
//
// Start it from check_native_input.sh. It needs the addresses of a few game
// globals and a few struct offsets, so it can read the view angles, the
// button state, the ammo and the player position.
//
// usage: check_native_input [--dinput] <exe> <workdir> <symbols> <offsets>
//        check_native_input --self-test <exe> <workdir> <symbols> <offsets>
//
// The self-test starts the same run again with --thief. In that run a small
// window of this program takes the focus during the fullscreen mode, and the
// self-test passes only when the run names that window once and stops.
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

#ifndef MN_GETHMENU
#define MN_GETHMENU	0x01E1
#endif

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
static int		watch_focus;		// 1 while the input checks run
static int		focus_lost;		// the focus went to another window, and it is reported
static char		intruder[80];	// title of the window that took the focus
static int		thief_mode;		// 1 in the self-test run that takes the focus
static int		thief_live;		// 1 once the self-test window starts to take it
static int		checks_here;		// checks printed in the current mode
static HWND		side_win;		// a window of this program that holds the focus
static const char *game_exe;		// the native game program to start
static const char *game_work;		// the folder that holds id1
static char		config_path[MAX_PATH];	// id1/config.cfg in the work folder

static const char	*mode = "windowed";
static int			r_cl, r_cls, r_dest, r_attack, r_mlook, r_forward;
static int			r_active, r_entities, r_quiet, r_dinput;
static int			o_stats, o_view, o_viewentity, o_entity_size, o_entity_origin;

static void pass (const char *name)
{
	printf ("PASS  %s\n", name);
	fflush (stdout);
	passed++;
}

// Another window took the focus, so the results do not count. Say which
// window it was, once, and let the checks stop.
static int	report_intruder (void)
{
	if (!intruder[0])
		return 0;

	if (!focus_lost)
	{
		focus_lost = 1;
		printf ("FAIL  %-10s another window took the focus (\"%s\")\n",
			mode, intruder);
		printf ("note: %s run stopped\n", mode);
		fflush (stdout);
		failed++;
	}

	return 1;
}

static void fail (const char *name)
{
	printf ("FAIL  %s\n", name);
	fflush (stdout);
	failed++;
}

// Report that the game did not come to the front, and name the window that
// holds the focus instead. "where" is the mode, or "start-up" before any
// mode runs.
static void fail_front (const char *where, const char *msg)
{
	HWND	fg = GetForegroundWindow ();
	char	title[80] = "";

	if (fg)
		GetWindowTextA (fg, title, sizeof (title));

	if (title[0])
		printf ("FAIL  %-10s %s (\"%s\")\n", where, msg, title);
	else
		printf ("FAIL  %-10s %s\n", where, msg);
	fflush (stdout);
	failed++;
}

static void check (const char *name, int ok)
{
	if (report_intruder ())
		return;

	printf ("%s  %-10s %s\n", ok ? "PASS" : "FAIL", mode, name);
	fflush (stdout);
	if (ok)
		passed++;
	else
		failed++;

	// the self-test lets its window act in the middle of the fullscreen
	// checks, which leaves a long stretch of checks that must not run
	checks_here++;
	if (thief_mode && !strcmp (mode, "fullscreen") && checks_here == 7)
		thief_live = 1;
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

// Put the game back in front without pumping messages, so pump can call it.
// Another program on the desktop can take the focus during the long run, and
// then the keys and the wheel go to that program instead of the game. Share
// the input queue of both threads, which is what lets Windows accept the
// request from a program that is not in front.
static void grab_front (void)
{
	HWND	fg = GetForegroundWindow ();
	DWORD	me, ft, gt;
	int		attached_fg, attached_game;

	if (fg == game)
		return;

	me = GetCurrentThreadId ();
	ft = GetWindowThreadProcessId (fg, NULL);
	gt = GetWindowThreadProcessId (game, NULL);

	attached_fg = ft && ft != me && AttachThreadInput (me, ft, TRUE);
	attached_game = gt && gt != me && gt != ft &&
		AttachThreadInput (me, gt, TRUE);

	BringWindowToTop (game);
	SetForegroundWindow (game);
	SetActiveWindow (game);
	SetFocus (game);

	if (attached_game)
		AttachThreadInput (me, gt, FALSE);
	if (attached_fg)
		AttachThreadInput (me, ft, FALSE);
}

// ---------------------------------------------------------------- other window
// The checks need a window of this program that takes the focus from the
// game: the self-test uses one to make the named failure, and the click check
// uses one that leaves the game visible. The window lives in this program, so
// there is no other file to build.
static const char *thief_title = "Focus Thief";

static LRESULT CALLBACK side_wnd (HWND h, UINT m, WPARAM w, LPARAM l)
{
	if (m == WM_PAINT)
	{
		PAINTSTRUCT	ps;
		HDC			dc = BeginPaint (h, &ps);

		TextOutA (dc, 20, 20, "focus", 5);
		EndPaint (h, &ps);
		return 0;
	}

	return DefWindowProc (h, m, w, l);
}

static void side_open (const char *title, int x, int y, int w, int h)
{
	WNDCLASSA wc;

	if (side_win)
		return;

	ZeroMemory (&wc, sizeof (wc));
	wc.lpfnWndProc = side_wnd;
	wc.hInstance = GetModuleHandle (NULL);
	wc.lpszClassName = "FocusSide";
	wc.hCursor = LoadCursor (NULL, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
	RegisterClassA (&wc);

	side_win = CreateWindowA ("FocusSide", title, WS_OVERLAPPEDWINDOW,
		x, y, w, h, NULL, NULL, wc.hInstance, NULL);
	if (side_win)
		ShowWindow (side_win, SW_SHOW);
}

static void side_close (void)
{
	if (side_win)
		DestroyWindow (side_win);
	side_win = NULL;
}

// Ask for the front, the way a program that wants it would.
static void side_take (void)
{
	HWND	fg = GetForegroundWindow ();
	DWORD	me = GetCurrentThreadId ();
	DWORD	ft = fg ? GetWindowThreadProcessId (fg, NULL) : 0;
	int		attached = ft && ft != me && AttachThreadInput (me, ft, TRUE);

	BringWindowToTop (side_win);
	SetForegroundWindow (side_win);
	SetActiveWindow (side_win);

	if (attached)
		AttachThreadInput (me, ft, FALSE);
}

// True for the Alt+Tab window Windows shows for a moment after the probe
// presses the keys. It is not another program, so it is not a thief.
static int is_switch_ui (HWND w)
{
	char cls[64];

	if (!GetClassNameA (w, cls, sizeof (cls)))
		return 0;

	return !strcmp (cls, "TaskSwitcherWnd") ||
		!strcmp (cls, "MultitaskingViewFrame") ||
		!strcmp (cls, "XamlExplorerHostIslandWindow");
}

// True when the window under the point belongs to the game.
static int game_under (POINT p)
{
	HWND w = WindowFromPoint (p);

	return w && GetAncestor (w, GA_ROOT) == game;
}

// A flag for pump: 0 while the focus checks want the game to lose the focus.
static int hold_front = 1;

// Keep the game in front. While the input checks run, note the title of the
// window that took the focus, so the run can stop and name it.
static void keep_front (void)
{
	HWND fg;

	if (!game)
		return;

	fg = GetForegroundWindow ();

	// The self-test wants the focus to go away again and again. Take it with
	// the window of this program, and let grab_front below bring the game
	// back, so the run must name a window it did not choose.
	if (thief_live)
	{
		if (fg == game)
		{
			side_open (thief_title, 80, 80, 320, 160);
			side_take ();
			return;
		}
	}
	else if (fg == game)
		return;

	// record the thief even while the game is let go, so a long stretch
	// without the front still ends in one named failure
	if (watch_focus && !is_switch_ui (fg))
		GetWindowTextA (fg, intruder, sizeof (intruder));

	if (hold_front)
		grab_front ();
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

		keep_front ();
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
		grab_front ();
		pump (400);

		if (GetForegroundWindow () == game)
			return 1;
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
// after every move it reads. Returns 1 when the pointer is back.
static int wait_center (POINT center, int ms)
{
	int i;

	for (i = 0; i < ms / 10; i++)
	{
		POINT p;

		keep_front ();
		GetCursorPos (&p);
		if (abs (p.x - center.x) < 2 && abs (p.y - center.y) < 2)
			return 1;
		Sleep (10);
	}

	return 0;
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

// A press and a release with no wait between them, like a quick tap.
static void mouse_tap (void)
{
	INPUT in[2];

	ZeroMemory (in, sizeof (in));
	in[0].type = INPUT_MOUSE;
	in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
	in[1].type = INPUT_MOUSE;
	in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
	SendInput (2, in, sizeof (INPUT));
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

// One click of another button must fire one shell.
static int button_fires (DWORD down, DWORD up)
{
	int shells = read_int (r_cl + o_stats + CL_SHELLS * 4);

	mouse (down);
	pump (150);
	mouse (up);
	pump (800);
	return read_int (r_cl + o_stats + CL_SHELLS * 4) < shells;
}

// A quick tap must fire one shell.
static int fast_click_fires (void)
{
	int shells = read_int (r_cl + o_stats + CL_SHELLS * 4);

	mouse_tap ();
	pump (800);
	return read_int (r_cl + o_stats + CL_SHELLS * 4) < shells;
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

// The letters, digits and space this program types, and their scan codes.
static const char type_chars[] = "abcdefghijklmnopqrstuvwxyz0123456789 ";
static const BYTE type_scans[] =
{
	0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26,
	0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D,
	0x15, 0x2C, 0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
	0x39
};

// Type a line into the console and press Enter.
static void type_text (const char *s)
{
	for (; *s; s++)
	{
		const char	*p = strchr (type_chars, *s);
		BYTE		scan;

		if (!p)
			continue;

		scan = type_scans[p - type_chars];
		key_event (scan, 0, 0);
		pump (30);
		key_event (scan, 0, 1);
		pump (30);
	}

	key_event (0x1C, 0, 0);
	pump (30);
	key_event (0x1C, 0, 1);
}

// The give command sets the shell count, so both modes keep ammo for the fire
// checks.
static int top_up_shells (void)
{
	tap (SCAN_BACKQUOTE, 0);
	pump (400);
	type_text ("give s 40");
	pump (500);
	tap (SCAN_BACKQUOTE, 0);
	pump (400);

	return read_int (r_cl + o_stats + CL_SHELLS * 4) == 40;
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

// A real Alt+Tab, the key combination Windows uses to switch windows.
static void alt_tab (void)
{
	INPUT in[4];

	ZeroMemory (in, sizeof (in));
	in[0].type = INPUT_KEYBOARD;
	in[0].ki.wVk = VK_MENU;
	in[1].type = INPUT_KEYBOARD;
	in[1].ki.wVk = VK_TAB;
	in[2].type = INPUT_KEYBOARD;
	in[2].ki.wVk = VK_TAB;
	in[2].ki.dwFlags = KEYEVENTF_KEYUP;
	in[3].type = INPUT_KEYBOARD;
	in[3].ki.wVk = VK_MENU;
	in[3].ki.dwFlags = KEYEVENTF_KEYUP;
	SendInput (4, in, sizeof (INPUT));
}

// A real Alt+F4, the key combination Windows uses to close a window.
static void alt_f4 (void)
{
	INPUT in[4];

	ZeroMemory (in, sizeof (in));
	in[0].type = INPUT_KEYBOARD;
	in[0].ki.wVk = VK_MENU;
	in[1].type = INPUT_KEYBOARD;
	in[1].ki.wVk = VK_F4;
	in[2].type = INPUT_KEYBOARD;
	in[2].ki.wVk = VK_F4;
	in[2].ki.dwFlags = KEYEVENTF_KEYUP;
	in[3].type = INPUT_KEYBOARD;
	in[3].ki.wVk = VK_MENU;
	in[3].ki.dwFlags = KEYEVENTF_KEYUP;
	SendInput (4, in, sizeof (INPUT));
}

// True when Windows shows a pointer over the window under the cursor.
// Alt+Tab until the game is not the front window. Windows can drop the first
// one when another window is busy.
static void alt_tab_away (void)
{
	int i;

	for (i = 0; i < 3; i++)
	{
		alt_tab ();
		pump (300);

		if (GetForegroundWindow () != game)
			return;
	}
}

static int cursor_shown (void)
{
	CURSORINFO ci;

	ci.cbSize = sizeof (ci);
	if (!GetCursorInfo (&ci))
		return 0;

	return (ci.flags & CURSOR_SHOWING) != 0;
}

// Move the pointer a little, so Windows asks the window for its cursor
// again, then wait until the pointer is shown (want 1) or hidden (want 0).
static int wait_cursor (POINT center, int want, int ms)
{
	int i;

	SetCursorPos (center.x, center.y);
	SetCursorPos (center.x + 4, center.y + 4);

	for (i = 0; i < ms / 20; i++)
	{
		keep_front ();
		if (cursor_shown () == want)
			return 1;
		Sleep (20);
	}

	return cursor_shown () == want;
}

// Wait until the game holds want at rva, for up to ms milliseconds.
static int wait_int (int rva, int want, int ms)
{
	int i;

	for (i = 0; i < ms / 20; i++)
	{
		keep_front ();
		if (read_int (rva) == want)
			return 1;
		Sleep (20);
	}

	keep_front ();
	return read_int (rva) == want;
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
		keep_front ();
		Sleep (10);
	}

	return seen;
}

// The game pulls the pointer back to the middle every frame while the mouse
// is active. Wait for that before a measurement, so no step is lost while the
// mouse is still starting after a window change.
static int mouse_ready (POINT center)
{
	int i;

	for (i = 0; i < 20; i++)
	{
		SetCursorPos (center.x + 20, center.y + 20);
		if (wait_center (center, 300))
			return 1;
	}

	return 0;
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
static void key_checks (POINT center)
{
	float	before[3], after[3];
	float	dx, dy, dz, dist = 0;
	int		held = 0, i;

	if (report_intruder ())
		return;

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

	// Hold forward for a moment and watch the player move. The player can
	// stand against a wall, so turn around once and try again.
	for (i = 0; i < 2; i++)
	{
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

		if (dist > 10)
			break;

		// about 19 pointer steps turn the view by 180 degrees
		move (center, 150, 0, 19);
		pump (500);
	}

	printf ("info: %s forward moved %.1f units\n", mode, dist);
	fflush (stdout);

	check ("forward key reaches the game", held);
	check ("forward key moves the player", dist > 10);

	if (report_intruder ())
		return;

	// the wheel is bound to fire in the run folder's config.cfg
	check ("wheel up fires", wheel_fires (WHEEL_DELTA));
	check ("wheel down fires", wheel_fires (-WHEEL_DELTA));
}

// Distance the player moves in the next ms milliseconds. A read that fails
// gives a negative value.
static float travel (int ms)
{
	float	before[3], after[3];
	float	dx, dy, dz;

	if (!read_origin (before))
		return -1;

	pump (ms);

	if (!read_origin (after))
		return -1;

	dx = after[0] - before[0];
	dy = after[1] - before[1];
	dz = after[2] - before[2];
	return sqrtf (dx*dx + dy*dy + dz*dz);
}

// Alt+Tab away from the game and back: the mouse and the sound must stop, the
// pointer must come back, and the game must work again. Returns 0 when another
// window takes the focus.
static int leave_return_checks (POINT center)
{
	int		stop_mouse, stop_sound, start_mouse, start_sound;
	float	yaw;

	check ("pointer hidden while in play", wait_cursor (center, 0, 500));

	if (report_intruder ())
		return 0;

	// take the focus away on purpose, so the window that gets it is not
	// called a thief
	watch_focus = 0;
	hold_front = 0;
	alt_tab_away ();

	stop_mouse = wait_int (r_active, 0, 1500);
	stop_sound = wait_int (r_quiet, 1, 1500);

	check ("alt-tab leaves the game", GetForegroundWindow () != game);
	check ("focus loss stops the mouse", stop_mouse);
	check ("focus loss quiets the sound", stop_sound);

	// put the game on top without the focus, so the pointer sits on it
	SetWindowPos (game, HWND_TOP, 0, 0, 0, 0,
		SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	check ("pointer comes back", wait_cursor (center, 1, 1000));

	// the game must come back on its own; a third window in front is a thief
	watch_focus = 1;
	check ("alt-tab comes back to the game", force_foreground ());
	hold_front = 1;

	if (report_intruder ())
		return 0;

	start_mouse = wait_int (r_active, 1, 1500);
	start_sound = wait_int (r_quiet, 0, 1500);

	check ("focus regain starts the mouse", start_mouse);
	check ("focus regain starts the sound", start_sound);
	check ("pointer hidden again", wait_cursor (center, 0, 500));

	if (report_intruder ())
		return 0;

	printf ("info: %s focus mouse %d %d, quiet %d %d\n", mode,
		stop_mouse, start_mouse, stop_sound, start_sound);
	fflush (stdout);

	yaw = read_yaw ();
	move (center, 150, 0, 3);
	check ("view turns after focus regain", fabs (read_yaw () - yaw) > 10);

	return 1;
}

// A click on the inactive game window must bring the focus back, and must not
// fire: the mouse starts on the click that activates the window. The game
// stays in front and a small window of this program takes the focus, so the
// game is visible but inactive while the click goes out.
static void click_to_focus_checks (POINT center)
{
	int		shells, ammo;

	watch_focus = 0;
	hold_front = 0;

	side_open ("Focus Target", GetSystemMetrics (SM_CXSCREEN) - 260,
		GetSystemMetrics (SM_CYSCREEN) - 140, 240, 120);
	side_take ();
	check ("another window takes the focus", wait_int (r_active, 0, 1500));
	check ("click to focus quiets the sound", wait_int (r_quiet, 1, 1500));

	SetCursorPos (center.x, center.y);
	pump (200);

	check ("game window under the pointer", game_under (center));

	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);

	// a quick tap on the inactive window must also bring it back
	mouse_tap ();
	pump (300);

	check ("click to focus comes back", wait_int (r_active, 1, 2000));
	check ("click to focus starts the sound", wait_int (r_quiet, 0, 2000));

	pump (800);

	check ("click to focus does not fire",
		read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
		read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);

	// the ignore flag must cover only that press: the game has the focus
	// again, so the next click must fire
	check ("mouse recenters after focus", mouse_ready (center));
	mouse (MOUSEEVENTF_LEFTDOWN);
	pump (150);
	mouse (MOUSEEVENTF_LEFTUP);
	pump (800);

	check ("click after focus fires",
		read_int (r_cl + o_stats + CL_SHELLS * 4) < shells ||
		read_int (r_cl + o_stats + CL_AMMO * 4) < ammo);
}

// With the small window in front, the pointer and the wheel must do nothing.
static void inactive_checks (POINT center)
{
	int		shells, ammo;
	float	yaw;

	side_take ();
	check ("second window takes the focus", wait_int (r_active, 0, 1500));

	// the pointer must not turn the view while the game is inactive
	yaw = read_yaw ();
	SetCursorPos (center.x + 150, center.y);
	pump (300);
	check ("view stays put while inactive", fabs (read_yaw () - yaw) < 1);
	SetCursorPos (center.x, center.y);
	pump (200);

	// the wheel must not fire while the game is inactive
	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);
	wheel (WHEEL_DELTA);
	pump (700);
	check ("wheel does not fire while inactive",
		read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
		read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);
}

// The ignore flag must not outlive the click. Take the focus with the small
// window, press to activate the game, and take the focus away again while the
// button is still down. That press must not fire, and the next click must go.
static void ignore_press_checks (POINT center)
{
	int		shells, ammo;

	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);

	mouse (MOUSEEVENTF_LEFTDOWN);
	pump (150);
	check ("press activates the game", wait_int (r_active, 1, 1500));
	side_take ();
	check ("focus leaves during the click", wait_int (r_active, 0, 1500));
	mouse (MOUSEEVENTF_LEFTUP);
	pump (200);

	if (!force_foreground ())
		fail ("front after a changed focus");
	else
	{
		check ("mouse back after a changed focus", wait_int (r_active, 1, 2000));
		pump (500);
		mouse_ready (center);
		check ("focus change during the click does not fire",
			read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
			read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);

		mouse (MOUSEEVENTF_LEFTDOWN);
		pump (150);
		mouse (MOUSEEVENTF_LEFTUP);
		pump (800);

		check ("click after a changed focus fires",
			read_int (r_cl + o_stats + CL_SHELLS * 4) < shells ||
			read_int (r_cl + o_stats + CL_AMMO * 4) < ammo);
	}
}

// A held button must not fire on the way out or on the way back: hold it,
// leave the game, and count the shots once it cannot fire any more.
static void held_button_checks (void)
{
	int		shells, ammo;

	mouse (MOUSEEVENTF_LEFTDOWN);
	pump (300);
	alt_tab_away ();
	check ("focus leaves while the button is held", wait_int (r_active, 0, 1500));

	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);

	mouse (MOUSEEVENTF_LEFTUP);
	pump (300);

	if (!force_foreground ())
		fail ("front after a held button");
	else
	{
		pump (500);
		check ("button is up after the focus change",
			(read_int (r_attack + KBUTTON_STATE) & 1) == 0);
		check ("held button does not fire on return",
			read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
			read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);
	}
}

// A held key must not stay down either: hold forward, leave the game, release
// outside, and come back.
static void held_key_checks (void)
{
	float	moved;

	key_event (SCAN_UPARROW, 1, 0);
	pump (300);
	alt_tab_away ();
	check ("focus leaves while the key is held", wait_int (r_active, 0, 1500));
	key_event (SCAN_UPARROW, 1, 1);
	pump (300);

	if (!force_foreground ())
		fail ("front after a held key");
	else
	{
		pump (500);
		check ("forward key is up after the focus change",
			(read_int (r_forward + KBUTTON_STATE) & 1) == 0);

		moved = travel (500);
		if (moved < 0)
			fail ("read the player position");
		else
			check ("held key does not move the player on return", moved < 10);
	}
}

// The ignore flag must cover the right button as well: a right press on the
// inactive window must bring the focus back without a shot.
static void right_click_checks (void)
{
	int		shells, ammo;

	side_take ();
	check ("second window takes the focus again", wait_int (r_active, 0, 1500));

	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);

	mouse (MOUSEEVENTF_RIGHTDOWN);
	pump (150);
	mouse (MOUSEEVENTF_RIGHTUP);
	pump (150);

	check ("right click to focus comes back", wait_int (r_active, 1, 2000));
	pump (800);

	check ("right click to focus does not fire",
		read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
		read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);
}

// Alt+Tab out and back, the click to focus, the ignore flag, the input that is
// held across a focus change, and the right button. Each step leaves the
// window as the next one needs it.
static void focus_checks (POINT center)
{
	if (!leave_return_checks (center))
		return;

	click_to_focus_checks (center);
	inactive_checks (center);
	ignore_press_checks (center);
	held_button_checks ();
	held_key_checks ();
	right_click_checks ();

	side_close ();
	hold_front = 1;
	watch_focus = 1;
}

// The middle of the game picture, in screen coordinates.
static POINT client_center (void)
{
	POINT	p;
	RECT	cr;

	GetClientRect (game, &cr);
	p.x = cr.right / 2;
	p.y = cr.bottom / 2;
	ClientToScreen (game, &p);
	return p;
}

// ---------------------------------------------------------------- frame input
// The title bar, the border and the minimize box, used with the real pointer.
// The game holds the pointer inside its picture while it is in front, so each
// step first lets the pointer go and puts the game on top without the focus.
// A real click on the frame then takes the game back.

// The hit test code Windows gives for a point of the game window.
static int hit_test (POINT p)
{
	return (int)SendMessage (game, WM_NCHITTEST, 0, MAKELPARAM (p.x, p.y));
}

// The middle of the first run of points that Windows calls want, scanning
// from x0 to x1 on the line y. A point on the edge of a frame area can change
// its hit test from one pixel to the next, so a test presses the middle.
static int find_hit (int x0, int x1, int y, int want, POINT *out)
{
	int		x, step, first = 0, run = 0;
	POINT	p;

	step = (x1 >= x0) ? 1 : -1;
	p.y = y;

	for (x = x0; ; x += step)
	{
		p.x = x;

		if (hit_test (p) == want)
		{
			if (!run)
				first = x;
			run++;
		}
		else
		{
			if (run >= 3)
			{
				out->x = (first + x - step) / 2;
				out->y = y;
				return 1;
			}
			run = 0;
		}

		if (x == x1)
			break;
	}

	if (run >= 3)
	{
		out->x = (first + x1) / 2;
		out->y = y;
		return 1;
	}

	return 0;
}

// A point in the middle of the title bar, clear of the buttons at the right.
static int caption_point (POINT *out)
{
	RECT	r;
	int		y;

	GetWindowRect (game, &r);
	y = r.top + GetSystemMetrics (SM_CYFRAME) +
		GetSystemMetrics (SM_CYCAPTION) / 2;

	return find_hit (r.left + (r.right - r.left) / 2, r.left + 60, y,
		HTCAPTION, out);
}

// A point on the right border, at the middle of the window height.
static int border_point (POINT *out)
{
	RECT	r;
	int		y;

	GetWindowRect (game, &r);
	y = r.top + (r.bottom - r.top) / 2;

	return find_hit (r.right - 1, r.right - 40, y, HTRIGHT, out);
}

// A point on the minimize button of the title bar, near the left side of the
// button: the system can count the last pixels of the frame as the next one.
static int minimize_point (POINT *out)
{
	RECT	r;
	POINT	p;
	int		x, y, run = 0, left = 0;

	GetWindowRect (game, &r);
	y = r.top + GetSystemMetrics (SM_CYFRAME) +
		GetSystemMetrics (SM_CYCAPTION) / 2;
	p.y = y;

	for (x = r.right - 2; x > r.right - 200; x--)
	{
		p.x = x;
		if (hit_test (p) == HTMINBUTTON)
		{
			left = x;
			run++;
		}
		else if (run)
			break;
	}

	if (run < 10)
		return 0;

	out->x = left + 5;
	out->y = y;
	return hit_test (*out) == HTMINBUTTON;
}

static int pointer_to (int x, int y);
static void frame_done (void);

// Say why a frame setup failed, so a stolen focus is easy to see.
static void frame_setup_note (int attempt, HWND fg, int active_ok, int ptr_ok,
	POINT target)
{
	char	title[80] = "", cls[60] = "";
	POINT	c;

	if (fg != side_win)
	{
		if (fg)
		{
			GetWindowTextA (fg, title, sizeof (title));
			GetClassNameA (fg, cls, sizeof (cls));
		}

		printf ("info: frame setup %d failed: the focus is \"%s\" "
			"(class \"%s\"), not the test window\n", attempt, title, cls);
	}
	else if (!active_ok)
	{
		printf ("info: frame setup %d failed: the game is still active\n",
			attempt);
	}
	else if (!ptr_ok)
	{
		GetCursorPos (&c);
		printf ("info: frame setup %d failed: the pointer is at %ld,%ld, "
			"not at %ld,%ld\n", attempt, (long)c.x, (long)c.y,
			(long)target.x, (long)target.y);
	}

	fflush (stdout);
}

// Let the pointer go and put the game above the other windows without the
// focus, so its frame is under the pointer while this program keeps the focus.
// A window that takes the focus during the setup spoils it, so the setup is
// tried once more, with the reason in the log.
static int frame_ready (POINT target)
{
	HWND	fg;
	int		try, active_ok, ptr_ok;

	watch_focus = 0;
	hold_front = 0;

	side_open ("Frame Target", 20, 20, 200, 100);

	for (try = 1; try <= 2; try++)
	{
		// a button held down from an earlier step keeps the pointer still
		if (GetAsyncKeyState (VK_LBUTTON) & 0x8000)
			mouse (MOUSEEVENTF_LEFTUP);
		if (GetAsyncKeyState (VK_RBUTTON) & 0x8000)
			mouse (MOUSEEVENTF_RIGHTUP);
		if (GetAsyncKeyState (VK_MBUTTON) & 0x8000)
			mouse (MOUSEEVENTF_MIDDLEUP);

		side_take ();

		SetWindowPos (game, HWND_TOP, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
		pump (300);

		fg = GetForegroundWindow ();
		active_ok = wait_int (r_active, 0, 1500);
		ptr_ok = (fg == side_win && active_ok) ?
			pointer_to (target.x, target.y) : 0;

		if (fg == side_win && active_ok && ptr_ok)
			return 1;

		frame_setup_note (try, fg, active_ok, ptr_ok, target);

		// give the other window time to finish, then try again
		pump (600);
	}

	frame_done ();
	return 0;
}

static void frame_done (void)
{
	side_close ();
	hold_front = 1;
	watch_focus = 1;
}

// Put the real pointer on a screen point, and return 1 when it is there.
// A plain move can be refused while another window takes the focus, so it is
// tried a few times and then the real mouse is moved instead.
static int pointer_to (int x, int y)
{
	POINT	c;
	INPUT	in;
	int		i;

	for (i = 0; i < 5; i++)
	{
		SetCursorPos (x, y);
		Sleep (20);
		GetCursorPos (&c);
		if (c.x == x && c.y == y)
			return 1;
	}

	ZeroMemory (&in, sizeof (in));
	in.type = INPUT_MOUSE;
	in.mi.dx = x * 65535 / (GetSystemMetrics (SM_CXSCREEN) - 1);
	in.mi.dy = y * 65535 / (GetSystemMetrics (SM_CYSCREEN) - 1);
	in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
	SendInput (1, &in, sizeof (in));
	Sleep (30);

	GetCursorPos (&c);
	return c.x == x && c.y == y;
}

// A real press, move and release on a point of the window frame. Returns 0
// when the pointer cannot reach the point, and sends no input then.
static int frame_drag (POINT from, int dx, int dy, int steps)
{
	int i;

	if (!pointer_to (from.x, from.y))
		return 0;

	pump (100);

	mouse (MOUSEEVENTF_LEFTDOWN);
	pump (200);

	for (i = 1; i <= steps; i++)
	{
		pointer_to (from.x + dx * i / steps, from.y + dy * i / steps);
		pump (80);
	}

	mouse (MOUSEEVENTF_LEFTUP);
	pump (400);
	return 1;
}

// A real click on a point of the window frame. Returns 0 when the pointer
// cannot reach the point.
static int frame_click (POINT p)
{
	if (!pointer_to (p.x, p.y))
		return 0;

	pump (100);
	mouse (MOUSEEVENTF_LEFTDOWN);
	pump (120);
	mouse (MOUSEEVENTF_LEFTUP);
	pump (500);
	return 1;
}

// Drag the title bar to move the window, click the title bar, and resize the
// window from the right border. No step may fire, and the mouse and the view
// must work after each one.
static void window_checks (void)
{
	POINT	p, center;
	RECT	r0, r1;
	float	yaw;
	int		shells, ammo, dx, dy, grew, ok;

	// --- drag the title bar
	if (!caption_point (&p))
	{
		fail ("title bar point");
		return;
	}

	if (!frame_ready (p))
	{
		fail ("pointer on the title bar");
		return;
	}

	GetWindowRect (game, &r0);
	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);

	ok = game_under (p);
	check ("title bar under the pointer", ok);
	if (!ok)
	{
		frame_done ();
		return;
	}

	if (!frame_drag (p, 60, 40, 6))
	{
		fail ("pointer on the title bar");
		frame_done ();
		return;
	}

	GetWindowRect (game, &r1);

	dx = r1.left - r0.left;
	dy = r1.top - r0.top;

	check ("title bar drag moves the window",
		abs (dx - 60) <= 25 && abs (dy - 40) <= 25);
	check ("title bar drag does not fire",
		read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
		read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);

	frame_done ();

	center = client_center ();
	mouse_ready (center);
	check ("mouse grabbed after the title bar drag", read_int (r_active) == 1);

	yaw = read_yaw ();
	move (center, 150, 0, 3);
	check ("view turns after the title bar drag", fabs (read_yaw () - yaw) > 10);

	if (report_intruder ())
		return;

	// --- a click on the title bar, with no move
	if (!caption_point (&p))
	{
		fail ("title bar point");
		return;
	}

	if (!frame_ready (p))
	{
		fail ("pointer on the title bar");
		return;
	}

	GetWindowRect (game, &r0);
	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);

	ok = game_under (p);
	check ("title bar under the pointer again", ok);
	if (!ok)
	{
		frame_done ();
		return;
	}

	if (!frame_click (p))
	{
		fail ("pointer on the title bar");
		frame_done ();
		return;
	}

	GetWindowRect (game, &r1);

	check ("title bar click comes back", GetForegroundWindow () == game);
	check ("title bar click does not move the window",
		r1.left == r0.left && r1.top == r0.top);
	check ("title bar click does not fire",
		read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
		read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);

	frame_done ();

	center = client_center ();
	mouse_ready (center);
	check ("mouse grabbed after the title bar click", read_int (r_active) == 1);

	yaw = read_yaw ();
	move (center, 150, 0, 3);
	check ("view turns after the title bar click", fabs (read_yaw () - yaw) > 10);

	if (report_intruder ())
		return;

	// --- resize from the right border
	if (!border_point (&p))
	{
		fail ("border point");
		return;
	}

	if (!frame_ready (p))
	{
		fail ("pointer on the border");
		return;
	}

	GetWindowRect (game, &r0);
	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);

	ok = game_under (p);
	check ("border under the pointer", ok);
	if (!ok)
	{
		frame_done ();
		return;
	}

	if (!frame_drag (p, 80, 0, 6))
	{
		fail ("pointer on the border");
		frame_done ();
		return;
	}

	GetWindowRect (game, &r1);

	grew = (r1.right - r1.left) - (r0.right - r0.left);

	check ("border drag grows the window", grew > 40 && grew < 120);
	check ("border drag does not fire",
		read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
		read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);

	frame_done ();

	center = client_center ();
	mouse_ready (center);
	check ("mouse grabbed after the resize", read_int (r_active) == 1);

	yaw = read_yaw ();
	move (center, 150, 0, 3);
	check ("view turns after the resize", fabs (read_yaw () - yaw) > 10);
}

// Click the minimize button with the real pointer, then bring the window back
// and check that the mouse, the sound and the view still work.
static void minimize_checks (void)
{
	POINT	p, center;
	float	yaw;
	int		shells, ammo, ok;

	if (!minimize_point (&p))
	{
		fail ("minimize button point");
		return;
	}

	if (!frame_ready (p))
	{
		fail ("pointer on the minimize button");
		return;
	}

	shells = read_int (r_cl + o_stats + CL_SHELLS * 4);
	ammo = read_int (r_cl + o_stats + CL_AMMO * 4);

	ok = game_under (p);
	check ("minimize button under the pointer", ok);
	if (!ok)
	{
		frame_done ();
		return;
	}

	if (!frame_click (p))
	{
		fail ("pointer on the minimize button");
		frame_done ();
		return;
	}

	check ("window minimizes", IsIconic (game) != 0);
	check ("minimize stops the mouse", wait_int (r_active, 0, 1500));
	check ("minimize quiets the sound", wait_int (r_quiet, 1, 1500));
	check ("minimize click does not fire",
		read_int (r_cl + o_stats + CL_SHELLS * 4) == shells &&
		read_int (r_cl + o_stats + CL_AMMO * 4) == ammo);

	ShowWindow (game, SW_RESTORE);
	pump (500);
	check ("window comes back", force_foreground ());

	check ("mouse comes back after minimize", wait_int (r_active, 1, 2000));
	check ("sound comes back after minimize", wait_int (r_quiet, 0, 2000));

	center = client_center ();
	mouse_ready (center);

	yaw = read_yaw ();
	move (center, 150, 0, 3);
	check ("view turns after minimize", fabs (read_yaw () - yaw) > 10);

	frame_done ();
}

// ---------------------------------------------------------------- close input
// The close box, the caption menu Close and Alt+F4, each with the mouse
// grabbed in play. The close must stop the game cleanly, give the pointer
// back to the desktop, and save the config.

// A point on the close box of the title bar, near its left side: the system
// can count the last pixels of the frame as the next button.
static int close_point (POINT *out)
{
	RECT	r;
	POINT	p;
	int		x, y, run = 0, left = 0;

	GetWindowRect (game, &r);
	y = r.top + GetSystemMetrics (SM_CYFRAME) +
		GetSystemMetrics (SM_CYCAPTION) / 2;
	p.y = y;

	for (x = r.right - 2; x > r.right - 200; x--)
	{
		p.x = x;
		if (hit_test (p) == HTCLOSE)
		{
			left = x;
			run++;
		}
		else if (run)
			break;
	}

	if (run < 10)
		return 0;

	out->x = left + 5;
	out->y = y;
	return hit_test (*out) == HTCLOSE;
}

// The popup menu that belongs to the game, if one is open.
static HWND game_menu (void)
{
	HWND	cur = NULL;

	while ((cur = FindWindowExA (NULL, cur, "#32768", NULL)) != NULL)
	{
		DWORD	wp = 0;

		GetWindowThreadProcessId (cur, &wp);
		if (wp == pid && IsWindowVisible (cur))
			return cur;
	}

	return NULL;
}

// The screen rectangle of the Close item of a menu, or 0 when it is not there.
static int menu_close_rect (HWND menu, RECT *out)
{
	HMENU	hm = (HMENU)SendMessageA (menu, MN_GETHMENU, 0, 0);
	int		count, i;

	if (!hm)
		return 0;

	count = GetMenuItemCount (hm);
	for (i = 0; i < count; i++)
	{
		if (GetMenuItemID (hm, i) == SC_CLOSE)
			return GetMenuItemRect (menu, hm, i, out) ||
				GetMenuItemRect (NULL, hm, i, out);
	}

	return 0;
}

// True when the saved config has a line with text.
static int config_has (const char *text)
{
	FILE	*f = fopen (config_path, "r");
	char	line[256];
	int		found = 0;

	if (!f)
		return 0;

	while (fgets (line, sizeof (line), f))
	{
		if (strstr (line, text))
		{
			found = 1;
			break;
		}
	}

	fclose (f);
	return found;
}

// True when the pointer is back on the desktop: shown, not clipped and free
// to move outside the old game window.
static int pointer_back (void)
{
	CURSORINFO	ci;
	RECT		clip;
	POINT		p;
	int			i;

	for (i = 0; i < 20; i++)
	{
		SetCursorPos (40, 40);
		Sleep (30);
		GetCursorPos (&p);
		ci.cbSize = sizeof (ci);
		if (GetCursorInfo (&ci) && (ci.flags & CURSOR_SHOWING) &&
			p.x == 40 && p.y == 40 && GetClipCursor (&clip) &&
			clip.left <= 0 && clip.top <= 0 &&
			clip.right >= GetSystemMetrics (SM_CXSCREEN) &&
			clip.bottom >= GetSystemMetrics (SM_CYSCREEN))
			return 1;
	}

	return 0;
}

// Set an archived cvar in the game through the real console, so the saved
// config can be told apart from the old one.
static void set_config_marker (int value)
{
	char	cmd[32];

	snprintf (cmd, sizeof (cmd), "sensitivity %d", value);
	tap (SCAN_BACKQUOTE, 0);
	pump (400);
	type_text (cmd);
	pump (500);
	tap (SCAN_BACKQUOTE, 0);
	pump (400);
}

static int run_checks (void)
{
	POINT	center;
	float	yaw0, yaw1, yaw2, yaw3, pitch0, pitch1, pitch2;
	int		shells0, shells1, shells2, ammo0, ammo1, held, released;

	intruder[0] = 0;
	checks_here = 0;

	// do not move the pointer or click while another program is in front
	if (!force_foreground () || GetForegroundWindow () != game)
	{
		fail_front (mode, "game window in front");
		return 0;
	}

	check ("game window in front", 1);
	watch_focus = 1;
	check ("mouse grabbed", read_int (r_active) == 1);
	check ("mouse look on", (read_int (r_mlook + KBUTTON_STATE) & 1) == 1);
	check ("shells topped up", top_up_shells ());

	center = client_center ();

	// The pointer can be far from the middle, and the first measured step
	// after a window change can be lost. Wait for the game to recenter it.
	check ("mouse recenters the pointer", mouse_ready (center));

	if (report_intruder ())
		return 1;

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

	if (report_intruder ())
		return 1;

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

	// the other buttons must fire as well
	check ("right click fires",
		button_fires (MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP));
	check ("middle click fires",
		button_fires (MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP));
	check ("fast click fires", fast_click_fires ());

	if (report_intruder ())
		return 1;

	key_checks (center);

	if (report_intruder ())
		return 1;

	focus_checks (center);

	if (!is_fullscreen ())
	{
		window_checks ();
		minimize_checks ();
	}

	// a theft in the last moments of a mode must still be named
	report_intruder ();

	return 1;
}

// Stop the game if it is still there, and close its process handle.
static void stop_game (void)
{
	if (proc)
	{
		if (WaitForSingleObject (proc, 1000) != WAIT_OBJECT_0)
			TerminateProcess (proc, 1);
		WaitForSingleObject (proc, 1000);
		CloseHandle (proc);
	}

	proc = NULL;
	game = NULL;
	base = NULL;
	pid = 0;
}

// Close the game and make sure it is gone, so the next run starts clean.
static void close_game (void)
{
	hold_front = 0;
	if (game)
		PostMessageA (game, WM_CLOSE, 0, 0);
	if (proc && WaitForSingleObject (proc, 5000) != WAIT_OBJECT_0)
		TerminateProcess (proc, 1);
	stop_game ();
}

// Start the game in the work folder and wait until its window is in front and
// the map is still. Returns 0 after printing the failure.
static int start_game (int use_dinput)
{
	STARTUPINFOA		si;
	PROCESS_INFORMATION	pi;
	char				cmd[512];
	float				yaw0;
	int					i, settled = 0;

	game = NULL;
	base = NULL;
	proc = NULL;
	pid = 0;
	intruder[0] = 0;
	focus_lost = 0;
	watch_focus = 0;
	hold_front = 1;

	snprintf (cmd, sizeof (cmd), "\"%s\" %s-scale 3 +map e1m1",
		game_exe, use_dinput ? "-dinput " : "");
	ZeroMemory (&si, sizeof (si));
	si.cb = sizeof (si);
	ZeroMemory (&pi, sizeof (pi));

	if (!CreateProcessA (NULL, cmd, NULL, NULL, FALSE, 0, NULL,
		(char *)game_work, &si, &pi))
	{
		printf ("FAIL  start the game (error %lu)\n", GetLastError ());
		fflush (stdout);
		failed++;
		return 0;
	}

	proc = pi.hProcess;
	pid = pi.dwProcessId;
	CloseHandle (pi.hThread);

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
		stop_game ();
		return 0;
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
		stop_game ();
		return 0;
	}

	pump (3000);
	if (!force_foreground ())
	{
		fail_front ("start-up", "game window in front");
		stop_game ();
		return 0;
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
		stop_game ();
		return 0;
	}

	return 1;
}

// Wait for the game to end after a close. Returns 1 on a clean exit, and
// stops the game if it stays open.
static int wait_exit_code (DWORD *code)
{
	*code = 1;
	if (WaitForSingleObject (proc, 5000) != WAIT_OBJECT_0)
	{
		TerminateProcess (proc, 1);
		WaitForSingleObject (proc, 1000);
		return 0;
	}

	if (!GetExitCodeProcess (proc, code))
		*code = 1;
	return 1;
}

// Say what the game did when a close check failed.
static void close_failed_note (const char *where, int closed, DWORD code)
{
	if (!closed || code != 0)
	{
		printf ("info: %s exit closed %d code %lu\n", where, closed,
			(unsigned long)code);
		fflush (stdout);
	}
}

// Click the close box of the title bar with the real pointer.
static void close_box_check (void)
{
	POINT	p;
	DWORD	code = 0;
	int		closed, grabbed, ok;

	mode = "close";
	if (!start_game (0))
		return;

	set_config_marker (7);
	grabbed = read_int (r_active) == 1;
	check ("close box: mouse grabbed", grabbed);
	if (!grabbed)
	{
		stop_game ();
		return;
	}

	if (!close_point (&p))
	{
		RECT	r;

		GetWindowRect (game, &r);
		printf ("info: close box point: rect %ld,%ld,%ld,%ld iconic %d "
			"style 0x%lx\n", (long)r.left, (long)r.top, (long)r.right,
			(long)r.bottom, IsIconic (game), (unsigned long)GetWindowLong (game, GWL_STYLE));
		fflush (stdout);
		fail ("close box point");
		stop_game ();
		return;
	}

	if (!frame_ready (p))
	{
		fail ("close box: pointer on the close box");
		stop_game ();
		return;
	}

	ok = game_under (p);
	check ("close box under the pointer", ok);
	if (!ok)
	{
		frame_done ();
		stop_game ();
		return;
	}

	if (!frame_click (p))
	{
		fail ("close box: pointer on the close box");
		frame_done ();
		stop_game ();
		return;
	}

	closed = wait_exit_code (&code);
	frame_done ();
	close_failed_note ("close box", closed, code);

	check ("close box: game closes", closed && code == 0);
	check ("close box: pointer comes back", pointer_back ());
	check ("close box: config saved", config_has ("sensitivity \"7\""));
	stop_game ();
}

// Right-click the title bar to open the caption menu, then click Close.
static void caption_menu_check (void)
{
	POINT	p;
	RECT	item;
	HWND	menu;
	DWORD	code = 0;
	int		closed, grabbed, i, ok, cx, cy;

	mode = "close";
	if (!start_game (0))
		return;

	set_config_marker (8);
	grabbed = read_int (r_active) == 1;
	check ("caption menu: mouse grabbed", grabbed);
	if (!grabbed)
	{
		stop_game ();
		return;
	}

	if (!caption_point (&p))
	{
		fail ("title bar point");
		stop_game ();
		return;
	}

	if (!frame_ready (p))
	{
		fail ("caption menu: pointer on the title bar");
		stop_game ();
		return;
	}

	ok = game_under (p);
	check ("title bar under the pointer", ok);
	if (!ok || !pointer_to (p.x, p.y))
	{
		fail ("caption menu: pointer on the title bar");
		frame_done ();
		stop_game ();
		return;
	}

	pump (100);
	mouse (MOUSEEVENTF_RIGHTDOWN);
	pump (120);
	mouse (MOUSEEVENTF_RIGHTUP);
	pump (500);

	menu = NULL;
	for (i = 0; i < 20 && !menu; i++)
	{
		menu = game_menu ();
		if (!menu)
			Sleep (50);
	}

	if (!menu || !menu_close_rect (menu, &item))
	{
		fail ("caption menu opens");
		frame_done ();
		stop_game ();
		return;
	}

	check ("caption menu opens", 1);
	cx = (item.left + item.right) / 2;
	cy = (item.top + item.bottom) / 2;
	if (!pointer_to (cx, cy))
	{
		fail ("caption menu: pointer on Close");
		frame_done ();
		stop_game ();
		return;
	}

	pump (100);
	mouse (MOUSEEVENTF_LEFTDOWN);
	pump (120);
	mouse (MOUSEEVENTF_LEFTUP);

	closed = wait_exit_code (&code);
	frame_done ();
	close_failed_note ("caption menu", closed, code);

	check ("caption menu: game closes", closed && code == 0);
	check ("caption menu: pointer comes back", pointer_back ());
	check ("caption menu: config saved", config_has ("sensitivity \"8\""));
	stop_game ();
}

// Send Alt+F4 with the real keyboard while the game is in front and the mouse
// is grabbed.
static void alt_f4_check (void)
{
	DWORD	code = 0;
	int		closed, grabbed;

	mode = "close";
	if (!start_game (0))
		return;

	set_config_marker (9);
	if (!force_foreground () || GetForegroundWindow () != game)
	{
		fail ("alt-f4: game window in front");
		stop_game ();
		return;
	}

	grabbed = read_int (r_active) == 1;
	check ("alt-f4: mouse grabbed", grabbed);
	if (!grabbed)
	{
		stop_game ();
		return;
	}

	alt_f4 ();
	closed = wait_exit_code (&code);
	frame_done ();
	close_failed_note ("alt-f4", closed, code);

	check ("alt-f4: game closes", closed && code == 0);
	check ("alt-f4: pointer comes back", pointer_back ());
	check ("alt-f4: config saved", config_has ("sensitivity \"9\""));
	stop_game ();
}

static void close_checks (void)
{
	close_box_check ();
	caption_menu_check ();
	alt_f4_check ();
}

// ---------------------------------------------------------------- self-test
// Run the checks again, with a window that takes the focus during the
// fullscreen mode, and pass only when that run names the window once and
// stops.
static void self_check (const char *name, int ok)
{
	printf ("%s  %-9s %s\n", ok ? "PASS" : "FAIL", "self-test", name);
	fflush (stdout);
	if (ok)
		passed++;
	else
		failed++;
}

static int self_test (const char *self, const char *exe, const char *work,
	const char *symbols, const char *offsets)
{
	STARTUPINFOA		si;
	PROCESS_INFORMATION	pi;
	SECURITY_ATTRIBUTES	sa;
	char				tmp[MAX_PATH], path[MAX_PATH], cmd[1200];
	char				*log = NULL, *line, *next, *summary = NULL;
	HANDLE				out, in;
	DWORD				got = 0, rc = 1, size;
	int					named = 0, named_ok = 0;
	int					stopped = 0, note_ok = 0, late_pass = 0, after = 0;

	if (!GetTempPathA (sizeof (tmp), tmp))
		tmp[0] = 0;
	snprintf (path, sizeof (path), "%sinput-self-test-%lu.log", tmp,
		(unsigned long)GetCurrentProcessId ());

	sa.nLength = sizeof (sa);
	sa.lpSecurityDescriptor = NULL;
	sa.bInheritHandle = TRUE;

	out = CreateFileA (path, GENERIC_WRITE, FILE_SHARE_READ, &sa,
		CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (out == INVALID_HANDLE_VALUE)
	{
		self_check ("the log file", 0);
		printf ("info: self-test log %s\n", path);
		fflush (stdout);
		return 1;
	}

	snprintf (cmd, sizeof (cmd), "\"%s\" --thief \"%s\" \"%s\" \"%s\" \"%s\"",
		self, exe, work, symbols, offsets);

	ZeroMemory (&si, sizeof (si)); si.cb = sizeof (si);
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = out;
	si.hStdError = out;
	ZeroMemory (&pi, sizeof (pi));

	if (!CreateProcessA (NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW,
		NULL, NULL, &si, &pi))
	{
		CloseHandle (out);
		self_check ("the self-test run starts", 0);
		printf ("info: self-test start error %lu\n", GetLastError ());
		fflush (stdout);
		DeleteFileA (path);
		return 1;
	}

	CloseHandle (out);

	if (WaitForSingleObject (pi.hProcess, 300000) != WAIT_OBJECT_0)
		TerminateProcess (pi.hProcess, 1);
	GetExitCodeProcess (pi.hProcess, &rc);
	CloseHandle (pi.hThread);
	CloseHandle (pi.hProcess);

	in = CreateFileA (path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (in != INVALID_HANDLE_VALUE)
	{
		size = GetFileSize (in, NULL);
		if (size > 0 && size < 65536)
		{
			log = malloc (size + 1);
			if (log && ReadFile (in, log, size, &got, NULL) && got == size)
				log[size] = 0;
			else
			{
				free (log);
				log = NULL;
			}
		}
		CloseHandle (in);
	}

	if (log)
	{
		for (line = log; *line; line = next)
		{
			size_t len;

			next = strchr (line, '\n');
			if (next)
				*next++ = 0;

			len = strlen (line);
			if (len && line[len - 1] == '\r')
				line[len - 1] = 0;

			if (!strncmp (line, "FAIL", 4))
			{
				if (strstr (line, "another window took the focus"))
				{
					named++;
					named_ok = strstr (line, "fullscreen") != NULL &&
						strstr (line, thief_title) != NULL;
					after = 1;
				}
			}
			else if (!strncmp (line, "note:", 5))
			{
				if (after && strstr (line, "fullscreen") &&
					strstr (line, "run stopped"))
				{
					stopped++;
					note_ok = 1;
				}
			}
			else if (after && !strncmp (line, "PASS", 4))
				late_pass = 1;

			if (after && strstr (line, "passed,") && strstr (line, "failed"))
				summary = line;
		}
	}

	self_check ("the window took the focus in fullscreen", named == 1 && named_ok);
	self_check ("exactly one named focus failure", named == 1);
	self_check ("the run stopped after it", rc == 1 && stopped == 1 && note_ok &&
		!late_pass);

	if (summary)
		printf ("info: self-test run %s\n", summary);

	if (failed)
		printf ("info: self-test log %s\n", path);
	else
		DeleteFileA (path);

	fflush (stdout);
	free (log);
	return failed ? 1 : 0;
}

int main (int argc, char **argv)
{
	int					use_dinput = 0;

	if (argc >= 2 && !strcmp (argv[1], "--dinput"))
	{
		use_dinput = 1;
		argv++;
		argc--;
	}

	if (argc >= 2 && !strcmp (argv[1], "--self-test"))
	{
		if (argc < 6)
		{
			printf ("usage: %s --self-test <exe> <workdir> <symbols> <offsets>\n",
				argv[0]);
			return 2;
		}
		return self_test (argv[0], argv[2], argv[3], argv[4], argv[5]);
	}

	if (argc >= 2 && !strcmp (argv[1], "--thief"))
	{
		if (argc < 6)
		{
			printf ("usage: %s --thief <exe> <workdir> <symbols> <offsets>\n",
				argv[0]);
			return 2;
		}
		thief_mode = 1;
		argv++;
		argc--;
	}

	if (argc < 5)
	{
		printf ("usage: %s [--dinput] <exe> <workdir> <symbols> <offsets>\n", argv[0]);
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
	r_quiet = pair (syms, nsyms, "vid_sound_quiet");
	r_dinput = pair (syms, nsyms, "dinput");

	o_stats = pair (ofs, nofs, "stats");
	o_view = pair (ofs, nofs, "viewangles");
	o_viewentity = pair (ofs, nofs, "viewentity");
	o_entity_size = pair (ofs, nofs, "entity_size");
	o_entity_origin = pair (ofs, nofs, "entity_origin");

	if (r_cl < 0 || r_cls < 0 || r_dest < 0 || r_attack < 0 || r_mlook < 0 ||
		r_forward < 0 || r_active < 0 || r_entities < 0 || r_quiet < 0 ||
		r_dinput < 0 ||
		o_stats < 0 || o_view < 0 || o_viewentity < 0 ||
		o_entity_size <= 0 || o_entity_origin < 0)
	{
		fail ("symbols and offsets found");
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	game_exe = argv[1];
	game_work = argv[2];
	snprintf (config_path, sizeof (config_path), "%s/id1/config.cfg", argv[2]);

	if (!start_game (use_dinput))
	{
		printf ("0 passed, 1 failed\n");
		return 1;
	}

	pass ("map ready (world still)");

	printf ("info: direct input %d\n", read_int (r_dinput));
	fflush (stdout);

	if (use_dinput)
	{
		// DirectInput reads the real device and ignores the clicks this
		// program sends, so this run only checks that the path starts.
		if (read_int (r_dinput) == 1)
			pass ("direct input is on");
		else
			fail ("direct input is on");

		close_game ();

		printf ("%d passed, %d failed\n", passed, failed);
		return failed ? 1 : 0;
	}

	mode = "windowed";
	if (run_checks ())
	{
		// a stolen focus already stopped one mode with a named failure; a
		// second mode would only fail for the same reason
		if (focus_lost)
		{
			close_game ();
			printf ("%d passed, %d failed\n", passed, failed);
			return 1;
		}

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

	// closing the game while the mouse is grabbed is checked in its own
	// fresh runs. A stolen focus already names the failure and stops.
	if (!focus_lost)
		close_checks ();

	printf ("%d passed, %d failed\n", passed, failed);
	return failed ? 1 : 0;
}
