#include "app/window_frame.h"
#include "core/model.h"
#include "platform/platform.h"

namespace
{
int gResizeEdge = 0;
POINT gResizeOrigin{};
RECT gResizeRect{};
}

int FrameEdgeAt(HWND hwnd, POINT pt)
{
	if (IsZoomed(hwnd)) return 0;
	RECT rc{};
	GetClientRect(hwnd, &rc);
	int border = S(4);
	bool left = pt.x < border;
	bool right = pt.x >= rc.right - border;
	bool top = pt.y < border;
	bool bottom = pt.y >= rc.bottom - border;
	if (pt.y < TitleH() && !top) return 0;
	int edge = 0;
	if (left) edge |= 1;
	if (right) edge |= 2;
	if (top) edge |= 4;
	if (bottom) edge |= 8;
	return edge;
}

bool FrameResizing()
{
	return gResizeEdge != 0;
}

void FrameBeginResize(HWND hwnd, POINT pt, int edge)
{
	gResizeEdge = edge;
	gResizeOrigin = pt;
	GetWindowRect(hwnd, &gResizeRect);
	SetCapture(hwnd);
}

void FrameUpdateResize(POINT pt)
{
	int dx = pt.x - gResizeOrigin.x;
	int dy = pt.y - gResizeOrigin.y;
	RECT r = gResizeRect;
	if (gResizeEdge & 1) r.left += dx;
	if (gResizeEdge & 2) r.right += dx;
	if (gResizeEdge & 4) r.top += dy;
	if (gResizeEdge & 8) r.bottom += dy;
	int minW = S(720), minH = S(460);
	if (r.right - r.left < minW)
	{
		if (gResizeEdge & 1) r.left = r.right - minW;
		else r.right = r.left + minW;
	}
	if (r.bottom - r.top < minH)
	{
		if (gResizeEdge & 4) r.top = r.bottom - minH;
		else r.bottom = r.top + minH;
	}
	SetWindowPos(g.hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
		SWP_NOZORDER | SWP_NOACTIVATE);
}

void FrameEndResize(HWND)
{
	gResizeEdge = 0;
	ReleaseCapture();
}

void FrameCancelResize()
{
	gResizeEdge = 0;
}
