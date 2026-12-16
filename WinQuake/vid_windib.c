/*
Copyright (C) 1996-1997 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// vid_windib.c -- Win32 video driver that draws with GDI, so it needs no
// third-party graphics library

#include "quakedef.h"
#include "winquake.h"
#include "d_local.h"

#define BASEWIDTH	320
#define BASEHEIGHT	200

HWND		mainwindow;
RECT		window_rect;
int			window_center_x, window_center_y;
qboolean	DDActive;		// this driver never uses DirectDraw

void (*vid_menudrawfn)(void) = NULL;
void (*vid_menukeyfn)(int key) = NULL;

unsigned short	d_8to16table[256];
unsigned		d_8to24table[256];

static byte			vid_buffer[BASEWIDTH*BASEHEIGHT];
static short		zbuffer[BASEWIDTH*BASEHEIGHT];
static byte			surfcache[256*1024];
// the header plus all 256 colours; a plain BITMAPINFO has room for one
static struct {
	BITMAPINFOHEADER	bmiHeader;
	RGBQUAD				bmiColors[256];
} vid_bmi;
static qboolean		vid_active;
static int			vid_locked;
static qboolean		vid_sound_quiet;
static qboolean		nc_press;		// a press on the frame took the focus back
static qboolean		vid_fullscreen;
static RECT			windowed_rect;
static LONG			windowed_style;

static byte	scantokey[128] = 
					{ 
//  0           1       2       3       4       5       6       7 
//  8           9       A       B       C       D       E       F 
	0  ,    27,     '1',    '2',    '3',    '4',    '5',    '6', 
	'7',    '8',    '9',    '0',    '-',    '=',    K_BACKSPACE, 9, // 0 
	'q',    'w',    'e',    'r',    't',    'y',    'u',    'i', 
	'o',    'p',    '[',    ']',    13 ,    K_CTRL,'a',  's',      // 1 
	'd',    'f',    'g',    'h',    'j',    'k',    'l',    ';', 
	'\'' ,    '`',    K_SHIFT,'\\',  'z',    'x',    'c',    'v',      // 2 
	'b',    'n',    'm',    ',',    '.',    '/',    K_SHIFT,'*', 
	K_ALT,' ',   0  ,    K_F1, K_F2, K_F3, K_F4, K_F5,   // 3 
	K_F6, K_F7, K_F8, K_F9, K_F10,  K_PAUSE,    0  , K_HOME, 
	K_UPARROW,K_PGUP,'-',K_LEFTARROW,'5',K_RIGHTARROW,'+',K_END, //4 
	K_DOWNARROW,K_PGDN,K_INS,K_DEL,0,0,             0,              K_F11, 
	K_F12,0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0,        // 5
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0, 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0,        // 6 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0, 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0         // 7 
}; 

/*
=======
MapKey

Map from windows to quake keynums
=======
*/
int MapKey (int key)
{
	key = (key>>16)&255;
	if (key > 127)
		return 0;

	return scantokey[key];
}

/*
================
ClearAllStates

Releases every key, so no key stays held after a focus change.
================
*/
static void ClearAllStates (void)
{
	int		i;

	for (i = 0; i < 256; i++)
		Key_Event (i, false);

	Key_ClearStates ();
	IN_ClearStates ();
}

/*
================
UpdateSound

One place decides when the game is silent: no focus or a minimized window.
================
*/
static void UpdateSound (void)
{
	qboolean	quiet = (!ActiveApp || Minimized);

	if (quiet == vid_sound_quiet)
		return;

	vid_sound_quiet = quiet;

	if (quiet)
		S_BlockSound ();
	else
		S_UnblockSound ();

	S_ClearBuffer ();
}

/*
================
UpdateCursor

Hides the pointer while the game window is active, and shows it again when
the window loses focus or is minimized.  The window cursor is set, not the
system cursor count, so other programs keep their own pointer.
================
*/
static void UpdateCursor (void)
{
	// the pointer must stay visible while a press on the frame is in use
	SetCursor ((ActiveApp && !Minimized && !nc_press) ? NULL :
		LoadCursor (NULL, IDC_ARROW));
}

/*
================
AppActivate

Stops sound and the mouse while the window is not active, then starts them
again when it comes back.
================
*/
void AppActivate (BOOL fActive, BOOL minimize)
{
	ActiveApp = fActive ? true : false;
	Minimized = minimize ? true : false;

	UpdateSound ();

	// these keep the request even before the mouse is set up, because on
	// Windows the mouse starts after the video. A press on the frame keeps
	// the pointer free, so the title bar and the border work.
	if (ActiveApp && !Minimized)
	{
		// a press on the frame keeps the pointer free, and the move or the
		// resize needs the capture, so do not touch the mouse then
		if (!nc_press)
			IN_ActivateMouse ();
	}
	else
		IN_DeactivateMouse ();

	UpdateCursor ();

	scr_fullupdate = 0;
}

static void UpdateWindowRect (void);

/*
================
ToggleFullscreen

Borderless fullscreen on the monitor the window is on, and back again.
================
*/
static void ToggleFullscreen (void)
{
	MONITORINFO	mi;
	HMONITOR	mon;

	if (!mainwindow)
		return;

	if (!vid_fullscreen)
	{
		windowed_style = GetWindowLong (mainwindow, GWL_STYLE);
		GetWindowRect (mainwindow, &windowed_rect);

		mon = MonitorFromWindow (mainwindow, MONITOR_DEFAULTTONEAREST);
		mi.cbSize = sizeof (mi);
		if (!GetMonitorInfo (mon, &mi))
			return;

		SetWindowLong (mainwindow, GWL_STYLE, WS_POPUP | WS_VISIBLE);
		SetWindowPos (mainwindow, HWND_TOP,
			mi.rcMonitor.left, mi.rcMonitor.top,
			mi.rcMonitor.right - mi.rcMonitor.left,
			mi.rcMonitor.bottom - mi.rcMonitor.top,
			SWP_FRAMECHANGED | SWP_NOZORDER);
		vid_fullscreen = true;
	}
	else
	{
		SetWindowLong (mainwindow, GWL_STYLE, windowed_style);
		SetWindowPos (mainwindow, HWND_TOP,
			windowed_rect.left, windowed_rect.top,
			windowed_rect.right - windowed_rect.left,
			windowed_rect.bottom - windowed_rect.top,
			SWP_FRAMECHANGED | SWP_NOZORDER);
		vid_fullscreen = false;
	}

	UpdateWindowRect ();
	IN_UpdateClipCursor ();
	scr_fullupdate = 0;
}

/*
================
UpdateWindowRect

Keeps the mouse clip area on the client area, even after a move.
================
*/
static void UpdateWindowRect (void)
{
	RECT	rc;
	POINT	topleft;

	if (!mainwindow)
		return;

	GetClientRect (mainwindow, &rc);
	topleft.x = topleft.y = 0;
	ClientToScreen (mainwindow, &topleft);

	window_rect.left = topleft.x;
	window_rect.top = topleft.y;
	window_rect.right = topleft.x + rc.right;
	window_rect.bottom = topleft.y + rc.bottom;
	window_center_x = (window_rect.left + window_rect.right) / 2;
	window_center_y = (window_rect.top + window_rect.bottom) / 2;
}

/*
================
DrawFrame

Copies the 8 bit screen buffer to the window with the current palette.
================
*/
static void DrawFrame (void)
{
	HDC		dc;
	RECT	rc;
	int		w, h;

	if (!vid_active || !mainwindow)
		return;

	GetClientRect (mainwindow, &rc);
	if (rc.right <= 0 || rc.bottom <= 0)
		return;

	// 320x200 is a 4:3 picture; keep that shape and fill the rest black
	w = rc.right;
	h = w * 3 / 4;

	if (h > rc.bottom)
	{
		h = rc.bottom;
		w = h * 4 / 3;
	}

	dc = GetDC (mainwindow);
	if (dc)
	{
		FillRect (dc, &rc, (HBRUSH)GetStockObject (BLACK_BRUSH));
		StretchDIBits (dc, (rc.right - w) / 2, (rc.bottom - h) / 2, w, h,
			0, 0, BASEWIDTH, BASEHEIGHT,
			vid_buffer, (BITMAPINFO *)&vid_bmi, DIB_RGB_COLORS, SRCCOPY);
		ReleaseDC (mainwindow, dc);
	}
}

/*
================
WndProc
================
*/
static LRESULT WINAPI WndProc (HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_CLOSE:
		Sys_Quit ();
		return 0;

	case WM_MOVE:
		UpdateWindowRect ();
		break;

	case WM_SIZE:
		// a minimized window must let the mouse and the sound go, even when
		// Windows does not send the focus change
		if (wParam == SIZE_MINIMIZED)
			nc_press = false;
		AppActivate (ActiveApp, wParam == SIZE_MINIMIZED);
		break;

	case WM_MOUSEACTIVATE:
		// the press that brings the window back must not fire a shot
		if (LOWORD (lParam) != HTCLIENT)
		{
			// the press is on the title bar or the border, so it does not
			// reach the game and the pointer must stay free
			nc_press = true;
			mouse_ignore_press = false;
		}
		else
			mouse_ignore_press = true;
		return MA_ACTIVATE;

	case WM_ENTERSIZEMOVE:
		// the pointer belongs to the title bar or the border now. Do not drop
		// the capture here: the move loop needs it for a resize.
		nc_press = true;
		UpdateCursor ();
		break;

	case WM_ACTIVATE:
		// A press that brings the window back must not take the pointer until
		// the button is up when the press is on the title bar or the border.
		// The pointer must stay there for the move or the resize.
		if (LOWORD (wParam) != WA_INACTIVE &&
			(GetAsyncKeyState (VK_LBUTTON) & 0x8000))
		{
			POINT	pt;

			GetCursorPos (&pt);
			if (GetAncestor (WindowFromPoint (pt), GA_ROOT) == hWnd &&
				SendMessage (hWnd, WM_NCHITTEST, 0,
					MAKELPARAM (pt.x, pt.y)) != HTCLIENT)
				nc_press = true;
		}
		AppActivate (LOWORD (wParam) != WA_INACTIVE, (BOOL)HIWORD (wParam));
		ClearAllStates ();
		break;

	case WM_SYSCHAR:
		// keep Alt-Space from opening the system menu
		break;

	case WM_SYSKEYDOWN:
		if (wParam == VK_RETURN && (lParam & (1L << 29)))
		{
			ToggleFullscreen ();
			break;
		}
		// Alt+F4 closes the window through the same path as the close box
		if (wParam == VK_F4 && (lParam & (1L << 29)))
		{
			PostMessage (hWnd, WM_CLOSE, 0, 0);
			break;
		}
		// fall through
	case WM_KEYDOWN:
		Key_Event (MapKey (lParam), true);
		break;

	case WM_KEYUP:
	case WM_SYSKEYUP:
		Key_Event (MapKey (lParam), false);
		break;

	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP:
	case WM_MOUSEMOVE:
		{
			int		buttons = 0;

			if (wParam & MK_LBUTTON)
				buttons |= 1;

			if (wParam & MK_RBUTTON)
				buttons |= 2;

			if (wParam & MK_MBUTTON)
				buttons |= 4;

			IN_MouseEvent (buttons);
		}
		break;

	case WM_MOUSEWHEEL:
		// Windows sends the wheel to the window under the pointer even when
		// another window has the focus, and the game must not bind it then
		if (!ActiveApp || Minimized)
			break;

		if ((short)HIWORD (wParam) > 0)
		{
			Key_Event (K_MWHEELUP, true);
			Key_Event (K_MWHEELUP, false);
		}
		else
		{
			Key_Event (K_MWHEELDOWN, true);
			Key_Event (K_MWHEELDOWN, false);
		}
		break;

	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT:
		{
			PAINTSTRUCT ps;
			BeginPaint (hWnd, &ps);
			EndPaint (hWnd, &ps);
			DrawFrame ();
		}
		return 0;

	case WM_SETCURSOR:
		// stop the arrow from coming back while the pointer is hidden
		if (ActiveApp && !Minimized && LOWORD (lParam) == HTCLIENT)
		{
			SetCursor (NULL);
			return TRUE;
		}
		break;
	}

	return DefWindowProc (hWnd, msg, wParam, lParam);
}

/*
================
VID_SetPalette
================
*/
void VID_SetPalette (unsigned char *palette)
{
	int i;

	if (!palette)
		return;

	for (i = 0; i < 256; i++)
	{
		vid_bmi.bmiColors[i].rgbRed = palette[i*3];
		vid_bmi.bmiColors[i].rgbGreen = palette[i*3+1];
		vid_bmi.bmiColors[i].rgbBlue = palette[i*3+2];
		vid_bmi.bmiColors[i].rgbReserved = 0;
	}
}

void VID_ShiftPalette (unsigned char *palette)
{
	VID_SetPalette (palette);
}

/*
================
VID_Init
================
*/
void VID_Init (unsigned char *palette)
{
	WNDCLASS	wc;
	RECT		rect;
	HINSTANCE	hInstance = global_hInstance;
	int			w, h, x, y;
	int			scale;
	static int	vid_scale = 2;

	memset (&wc, 0, sizeof (wc));
	wc.style = CS_OWNDC;
	wc.lpfnWndProc = WndProc;
	wc.hIcon = LoadIcon (hInstance, MAKEINTRESOURCE (1));
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursor (NULL, IDC_ARROW);
	wc.lpszClassName = "WinQuake";
	if (!RegisterClass (&wc) && GetLastError () != ERROR_CLASS_ALREADY_EXISTS)
		Sys_Error ("VID_Init: couldn't register the window class");

	rect.left = rect.top = 0;
	scale = COM_CheckParm ("-scale");
	if (scale && scale < com_argc - 1)
		vid_scale = Q_atoi (com_argv[scale + 1]);

	if (vid_scale < 1)
		vid_scale = 1;
	if (vid_scale > 4)
		vid_scale = 4;

	rect.right = BASEWIDTH * vid_scale;
	rect.bottom = BASEHEIGHT * vid_scale;
	AdjustWindowRect (&rect,
		WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
		WS_THICKFRAME | WS_MAXIMIZEBOX, FALSE);
	w = rect.right - rect.left;
	h = rect.bottom - rect.top;
	x = (GetSystemMetrics (SM_CXSCREEN) - w) / 2;
	y = (GetSystemMetrics (SM_CYSCREEN) - h) / 2;

	mainwindow = CreateWindow ("WinQuake", "WinQuake",
		WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
		WS_THICKFRAME | WS_MAXIMIZEBOX,
		x < 0 ? 0 : x, y < 0 ? 0 : y, w, h,
		NULL, NULL, hInstance, NULL);
	if (!mainwindow)
		Sys_Error ("VID_Init: couldn't create the window");

	ShowWindow (mainwindow, global_nCmdShow);
	UpdateWindow (mainwindow);

	if (hwnd_dialog)
	{
		DestroyWindow (hwnd_dialog);
		hwnd_dialog = NULL;
	}

	memset (&vid_bmi, 0, sizeof (vid_bmi));
	vid_bmi.bmiHeader.biSize = sizeof (BITMAPINFOHEADER);
	vid_bmi.bmiHeader.biWidth = BASEWIDTH;
	vid_bmi.bmiHeader.biHeight = -BASEHEIGHT;	// top row first
	vid_bmi.bmiHeader.biPlanes = 1;
	vid_bmi.bmiHeader.biBitCount = 8;
	vid_bmi.bmiHeader.biCompression = BI_RGB;
	vid_bmi.bmiHeader.biClrUsed = 256;

	vid.maxwarpwidth = WARP_WIDTH;
	vid.maxwarpheight = WARP_HEIGHT;
	vid.width = vid.conwidth = BASEWIDTH;
	vid.height = vid.conheight = BASEHEIGHT;
	vid.aspect = 0.75;
	vid.numpages = 1;
	vid.colormap = host_colormap;
	vid.fullbright = 256 - LittleLong (*((int *)vid.colormap + 2048));
	vid.buffer = vid.conbuffer = vid_buffer;
	vid.rowbytes = vid.conrowbytes = BASEWIDTH;

	d_pzbuffer = zbuffer;
	D_InitCaches (surfcache, sizeof (surfcache));

	vid_active = true;
	UpdateWindowRect ();
	VID_SetPalette (palette);
	UpdateCursor ();
}

/*
================
VID_Shutdown
================
*/
void VID_Shutdown (void)
{
	vid_active = false;

	if (mainwindow)
	{
		DestroyWindow (mainwindow);
		mainwindow = NULL;
	}
}

/*
================
VID_Update
================
*/
void VID_Update (vrect_t *rects)
{
	(void)rects;

	// A press on the frame that brought the window back can end without a
	// move, and then Windows sends no end of the move to the game. Take the
	// mouse here. The game does not draw while a move or a resize has the
	// pointer, so this cannot run in the middle of one.
	if (nc_press && !(GetKeyState (VK_LBUTTON) & 0x8000))
	{
		nc_press = false;
		// the press that brought the window back is over, so the next one
		// must fire
		mouse_ignore_press = false;
		if (GetForegroundWindow () == mainwindow && !Minimized)
			AppActivate (TRUE, FALSE);
		else
			UpdateCursor ();
	}

	UpdateWindowRect ();
	DrawFrame ();
}

int VID_GetMode (void)
{
	return 0;	// one mode: 320x200, scaled to the window size
}

void VID_SetDefaultMode (void)
{
}

int VID_ForceUnlockedAndReturnState (void)
{
	int old = vid_locked;

	vid_locked = 0;
	return old;
}

void VID_ForceLockState (int lk)
{
	vid_locked = lk;
}

/*
================
D_BeginDirectRect

Draws the loading plaque straight into the screen buffer.
================
*/
void D_BeginDirectRect (int x, int y, byte *pbitmap, int width, int height)
{
	int row;

	if (!pbitmap || width <= 0 || height <= 0)
		return;
	if (x < 0 || y < 0 || x + width > BASEWIDTH || y + height > BASEHEIGHT)
		return;

	for (row = 0; row < height; row++)
		memcpy (vid_buffer + (y + row)*BASEWIDTH + x, pbitmap + row*width, width);

	DrawFrame ();
}

void D_EndDirectRect (int x, int y, int width, int height)
{
	(void)x; (void)y; (void)width; (void)height;
}
