#include "platform/platform.h"
#include "core/model.h"

#include <cstdint>
#include <unordered_map>

// Solid brush/pen cache: Fill/Line are called hundreds of times per paint.
// Creating and deleting a GDI object for every cell is a measurable CPU and
// GDI-handle churn source, especially while tracking the mouse.
static HBRUSH CachedBrush(COLORREF color)
{
	static std::unordered_map<COLORREF, HBRUSH> brushes;
	auto found = brushes.find(color);
	if (found != brushes.end()) return found->second;

	if (brushes.size() > 512)
	{
		for (auto& item : brushes) DeleteObject(item.second);
		brushes.clear();
	}
	HBRUSH brush = CreateSolidBrush(color);
	brushes[color] = brush;
	return brush;
}

static HPEN CachedPen(COLORREF color, int width)
{
	if (width < 1) width = 1;
	uint64_t key = ((uint64_t)color << 8) | (uint32_t)width;
	static std::unordered_map<uint64_t, HPEN> pens;
	auto found = pens.find(key);
	if (found != pens.end()) return found->second;

	if (pens.size() > 256)
	{
		for (auto& item : pens) DeleteObject(item.second);
		pens.clear();
	}
	HPEN pen = CreatePen(PS_SOLID, width, color);
	pens[key] = pen;
	return pen;
}

void Fill(HDC dc, const RECT& rect, COLORREF color)
{
	if (rect.right <= rect.left || rect.bottom <= rect.top) return;
	FillRect(dc, &rect, CachedBrush(color));
}

void FillAlpha(HDC dc, const RECT& rect, COLORREF color, BYTE alpha)
{
	if (rect.right <= rect.left || rect.bottom <= rect.top || alpha == 0) return;

	// 1x1 32bpp 源位图 + AlphaBlend 拉伸，保持框选覆盖处图标和文字可见。
	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = 1;
	info.bmiHeader.biHeight = 1;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!bitmap || !bits) return;
	BYTE* pixel = (BYTE*)bits;
	pixel[0] = GetBValue(color);
	pixel[1] = GetGValue(color);
	pixel[2] = GetRValue(color);
	pixel[3] = 255;

	HDC source = CreateCompatibleDC(dc);
	if (!source)
	{
		DeleteObject(bitmap);
		return;
	}
	HGDIOBJ old = SelectObject(source, bitmap);
	BLENDFUNCTION blend{ AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
	AlphaBlend(dc, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
		source, 0, 0, 1, 1, blend);
	SelectObject(source, old);
	DeleteDC(source);
	DeleteObject(bitmap);
}

void Frame(HDC dc, const RECT& rect, COLORREF color)
{
	HBRUSH brush = (HBRUSH)GetStockObject(NULL_BRUSH);
	HPEN pen = CachedPen(color, 1);
	HGDIOBJ oldBrush = SelectObject(dc, brush);
	HGDIOBJ oldPen = SelectObject(dc, pen);
	Rectangle(dc, rect.left, rect.top, rect.right, rect.bottom);
	SelectObject(dc, oldPen);
	SelectObject(dc, oldBrush);
}

void Line(HDC dc, int x1, int y1, int x2, int y2, COLORREF color)
{
	HPEN pen = CachedPen(color, 1);
	HGDIOBJ old = SelectObject(dc, pen);
	MoveToEx(dc, x1, y1, nullptr);
	LineTo(dc, x2, y2);
	SelectObject(dc, old);
}

void Text(HDC dc, const std::wstring& value, const RECT& rect, COLORREF color, HFONT font, UINT flags)
{
	HGDIOBJ oldFont = SelectObject(dc, font ? font : g.fontUi);
	SetTextColor(dc, color);
	SetBkMode(dc, TRANSPARENT);
	RECT box = rect;
	DrawTextW(dc, value.c_str(), (int)value.size(), &box, flags | DT_NOPREFIX);
	SelectObject(dc, oldFont);
}

void RoundFill(HDC dc, const RECT& rect, int radius, COLORREF color)
{
	HBRUSH brush = CachedBrush(color);
	HGDIOBJ oldBrush = SelectObject(dc, brush);
	HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
	RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
	SelectObject(dc, oldPen);
	SelectObject(dc, oldBrush);
}

void RoundFrame(HDC dc, const RECT& rect, int radius, COLORREF color, int thickness)
{
	HBRUSH brush = (HBRUSH)GetStockObject(NULL_BRUSH);
	HPEN pen = CachedPen(color, thickness);
	HGDIOBJ oldBrush = SelectObject(dc, brush);
	HGDIOBJ oldPen = SelectObject(dc, pen);
	RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
	SelectObject(dc, oldPen);
	SelectObject(dc, oldBrush);
}

COLORREF Mix(COLORREF a, COLORREF b, int percentB)
{
	if (percentB < 0) percentB = 0;
	if (percentB > 100) percentB = 100;
	int r = (GetRValue(a) * (100 - percentB) + GetRValue(b) * percentB) / 100;
	int gg = (GetGValue(a) * (100 - percentB) + GetGValue(b) * percentB) / 100;
	int bb = (GetBValue(a) * (100 - percentB) + GetBValue(b) * percentB) / 100;
	return RGB(r, gg, bb);
}

// ---------------------------------------------------------------------------
//  Theme and fonts
// ---------------------------------------------------------------------------

HDC PaintSurface::Begin(HDC target, const RECT& rect)
{
	// target 由调用方在 End() 里整块贴回来；这里只负责给出离屏 DC。
	(void)target;
	int w = rect.right - rect.left;
	int h = rect.bottom - rect.top;
	if (w <= 0 || h <= 0) return nullptr;

	if (!bitmap || width != w || height != h)
	{
		Release();
		HDC screen = GetDC(nullptr);
		dc = CreateCompatibleDC(screen);
		bitmap = CreateCompatibleBitmap(screen, w, h);
		ReleaseDC(nullptr, screen);
		if (!dc || !bitmap) { Release(); return nullptr; }
		old = SelectObject(dc, bitmap);
		width = w;
		height = h;
	}
	partial = false;
	savedDc = 0;
	return dc;
}

HDC PaintSurface::BeginDirty(HDC target, const RECT& client, const RECT& dirtyRect)
{
	(void)target;
	RECT clipped = dirtyRect;
	if (clipped.left < client.left) clipped.left = client.left;
	if (clipped.top < client.top) clipped.top = client.top;
	if (clipped.right > client.right) clipped.right = client.right;
	if (clipped.bottom > client.bottom) clipped.bottom = client.bottom;
	if (clipped.right <= clipped.left || clipped.bottom <= clipped.top) return nullptr;

	int w = client.right - client.left;
	int h = client.bottom - client.top;
	if (w <= 0 || h <= 0) return nullptr;
	bool fresh = false;
	if (!dc || !bitmap)
	{
		// 一次按显示器工作区开够，最大化/还原/拉伸窗口时不再重新分配位图，
		// 避免每次改尺寸都要新建 20 MB 级 DIB 造成的整窗闪烁。
		int allocW = w;
		int allocH = h;
		MONITORINFO info{};
		info.cbSize = sizeof(info);
		HMONITOR monitor = g.hwnd ? MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
		if (monitor && GetMonitorInfoW(monitor, &info))
		{
			MONITORINFO work = info;
			if (work.rcWork.right - work.rcWork.left > allocW) allocW = work.rcWork.right - work.rcWork.left;
			if (work.rcWork.bottom - work.rcWork.top > allocH) allocH = work.rcWork.bottom - work.rcWork.top;
		}
		HDC screen = GetDC(nullptr);
		dc = CreateCompatibleDC(screen);
		bitmap = CreateCompatibleBitmap(screen, allocW, allocH);
		ReleaseDC(nullptr, screen);
		if (!dc || !bitmap) { Release(); return nullptr; }
		old = SelectObject(dc, bitmap);
		width = allocW;
		height = allocH;
		fresh = true;
	}
	else if (width < w || height < h)
	{
		// 超出预分配尺寸（换到更大的显示器）时才重建。
		Release();
		HDC screen = GetDC(nullptr);
		dc = CreateCompatibleDC(screen);
		bitmap = CreateCompatibleBitmap(screen, w, h);
		ReleaseDC(nullptr, screen);
		if (!dc || !bitmap) { Release(); return nullptr; }
		old = SelectObject(dc, bitmap);
		width = w;
		height = h;
		fresh = true;
	}

	// 位图刚建，里面是空的；此时只能整窗重画，否则旧画面会残留。
	if (fresh) clipped = client;

	dirty = clipped;
	partial = true;
	savedDc = SaveDC(dc);
	// 让 DrawAll 继续使用客户区绝对坐标；只把失效矩形平移到后台位图原点，
	// 再用设备坐标裁剪到该矩形，避免整窗重画。
	SetViewportOrgEx(dc, -clipped.left, -clipped.top, nullptr);
	HRGN clip = CreateRectRgn(0, 0, clipped.right - clipped.left, clipped.bottom - clipped.top);
	if (clip)
	{
		SelectClipRgn(dc, clip);
		DeleteObject(clip);
	}
	return dc;
}

void PaintSurface::End(HDC target)
{
	if (!dc) return;
	if (partial)
	{
		EndDirty(target);
		return;
	}
	BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
}

void PaintSurface::EndDirty(HDC target)
{
	if (!dc || !partial) return;
	RestoreDC(dc, savedDc);
	savedDc = 0;
	partial = false;
	BitBlt(target, dirty.left, dirty.top,
		dirty.right - dirty.left, dirty.bottom - dirty.top, dc, 0, 0, SRCCOPY);
}

void PaintSurface::Release()
{
	if (dc)
	{
		if (savedDc) RestoreDC(dc, savedDc);
		if (old) SelectObject(dc, old);
		DeleteDC(dc);
	}
	if (bitmap) DeleteObject(bitmap);
	dc = nullptr;
	bitmap = nullptr;
	old = nullptr;
	width = 0;
	height = 0;
	savedDc = 0;
	partial = false;
	dirty = RECT{};
}
