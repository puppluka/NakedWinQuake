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
#define WINDOWWIDTH	640
#define WINDOWHEIGHT	400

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

	if (!vid_active || !mainwindow)
		return;

	GetClientRect (mainwindow, &rc);
	if (rc.right <= 0 || rc.bottom <= 0)
		return;

	dc = GetDC (mainwindow);
	if (dc)
	{
		StretchDIBits (dc, 0, 0, rc.right, rc.bottom, 0, 0, BASEWIDTH, BASEHEIGHT,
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
	(void)lParam;

	switch (msg)
	{
	case WM_CLOSE:
		Sys_Quit ();
		return 0;

	case WM_MOVE:
		UpdateWindowRect ();
		break;

	case WM_SIZE:
		Minimized = (wParam == SIZE_MINIMIZED);
		break;

	case WM_ACTIVATEAPP:
		ActiveApp = wParam ? true : false;
		if (mouseinitialized)
		{
			if (ActiveApp)
				IN_ActivateMouse ();
			else
				IN_DeactivateMouse ();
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
		if (!mouseinitialized)
			return TRUE;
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

	memset (&wc, 0, sizeof (wc));
	wc.style = CS_OWNDC;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursor (NULL, IDC_ARROW);
	wc.lpszClassName = "WinQuake";
	if (!RegisterClass (&wc) && GetLastError () != ERROR_CLASS_ALREADY_EXISTS)
		Sys_Error ("VID_Init: couldn't register the window class");

	rect.left = rect.top = 0;
	rect.right = WINDOWWIDTH;
	rect.bottom = WINDOWHEIGHT;
	AdjustWindowRect (&rect,
		WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
	w = rect.right - rect.left;
	h = rect.bottom - rect.top;
	x = (GetSystemMetrics (SM_CXSCREEN) - w) / 2;
	y = (GetSystemMetrics (SM_CYSCREEN) - h) / 2;

	mainwindow = CreateWindow ("WinQuake", "WinQuake",
		WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
		x < 0 ? 0 : x, y < 0 ? 0 : y, w, h,
		NULL, NULL, hInstance, NULL);
	if (!mainwindow)
		Sys_Error ("VID_Init: couldn't create the window");

	ShowWindow (mainwindow, global_nCmdShow);
	UpdateWindow (mainwindow);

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

	UpdateWindowRect ();
	DrawFrame ();
}

int VID_GetMode (void)
{
	return 0;	// one mode: 320x200 in a 640x400 window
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
