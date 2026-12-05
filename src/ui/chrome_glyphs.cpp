#include "ui/ui.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <cstdio>

void DrawLock(HDC dc, RECT box, COLORREF color)
{
	int left = box.left;
	int top = box.top;
	int right = box.right;
	int bottom = box.bottom;

	HBRUSH brush = CreateSolidBrush(color);
	RECT body{ left + 1, top + (bottom - top) / 2, right - 1, bottom };
	FillRect(dc, &body, brush);
	DeleteObject(brush);

	HPEN pen = CreatePen(PS_SOLID, 1, color);
	HGDIOBJ old = SelectObject(dc, pen);
	MoveToEx(dc, left + 2, top + (bottom - top) / 2, nullptr);
	LineTo(dc, left + 2, top + 2);
	LineTo(dc, right - 2, top + 2);
	LineTo(dc, right - 2, top + (bottom - top) / 2);
	SelectObject(dc, old);
	DeleteObject(pen);
}
void DrawChevron(HDC dc, RECT box, int direction, COLORREF color, bool enabled)
{
	int cx = (box.left + box.right) / 2;
	int cy = (box.top + box.bottom) / 2;
	int arm = S(4);
	POINT points[3];
	if (direction == 0)
	{
		points[0] = { cx + arm, cy - arm };
		points[1] = { cx - arm, cy };
		points[2] = { cx + arm, cy + arm };
	}
	else if (direction == 1)
	{
		points[0] = { cx - arm, cy - arm };
		points[1] = { cx + arm, cy };
		points[2] = { cx - arm, cy + arm };
	}
	else if (direction == 2)
	{
		points[0] = { cx - arm, cy + arm };
		points[1] = { cx, cy - arm };
		points[2] = { cx + arm, cy + arm };
	}
	else
	{
		// 3 = 向下："∨"，展开态用这一个（第 171 条）。
		points[0] = { cx - arm, cy - arm };
		points[1] = { cx, cy + arm };
		points[2] = { cx + arm, cy - arm };
	}

	HPEN pen = CreatePen(PS_SOLID, S(2), enabled ? color : Mix(color, g.cChrome, 55));
	HGDIOBJ old = SelectObject(dc, pen);
	Polyline(dc, points, 3);
	SelectObject(dc, old);
	DeleteObject(pen);
}
void DrawWindowGlyph(HDC dc, RECT box, int kind, COLORREF color)
{
	int cx = (box.left + box.right) / 2;
	int cy = (box.top + box.bottom) / 2;
	int size = S(10);
	HPEN pen = CreatePen(PS_SOLID, 1, color);
	HGDIOBJ old = SelectObject(dc, pen);

	if (kind == 0)
	{
		MoveToEx(dc, cx - size / 2, cy, nullptr);
		LineTo(dc, cx + size / 2 + 1, cy);
	}
	else if (kind == 1)
	{
		HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
		Rectangle(dc, cx - size / 2, cy - size / 2, cx + size / 2 + 1, cy + size / 2 + 1);
		SelectObject(dc, oldBrush);
	}
	else if (kind == 2)
	{
		HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
		Rectangle(dc, cx - size / 2, cy - size / 2 + 2, cx + size / 2 - 1, cy + size / 2);
		Rectangle(dc, cx - size / 2 + 2, cy - size / 2, cx + size / 2 + 1, cy + size / 2 - 2);
		SelectObject(dc, oldBrush);
	}
	else
	{
		MoveToEx(dc, cx - size / 2, cy - size / 2, nullptr);
		LineTo(dc, cx + size / 2 + 1, cy + size / 2 + 1);
		MoveToEx(dc, cx + size / 2, cy - size / 2, nullptr);
		LineTo(dc, cx - size / 2 - 1, cy + size / 2 + 1);
	}

	SelectObject(dc, old);
	DeleteObject(pen);
}

// ---------------------------------------------------------------------------
//  Drawing
// ---------------------------------------------------------------------------
