#include "app/app.h"
#include "ui/pane.h"
#include "app/window_input.h"
#include "app/window_input_internal.h"
#include "core/model.h"
#include "navigation/navigation.h"
#include "platform/platform.h"
#include "ui/ui.h"

#include <windows.h>
static RECT MarqueeRect(POINT a, POINT b)
{
	int left = a.x < b.x ? a.x : b.x;
	int top = a.y < b.y ? a.y : b.y;
	int right = a.x > b.x ? a.x : b.x;
	int bottom = a.y > b.y ? a.y : b.y;
	return RECT{ left, top, right + 1, bottom + 1 };
}

static void UpdateMarqueeScroll(HWND hwnd)
{
	int dx = 0;
	int dy = 0;
	if (g.marqueeActive)
	{
		RECT list = ListRect();
		int edge = S(22);
		bool moved = g.marqueePoint.x != g.marqueeStart.x || g.marqueePoint.y != g.marqueeStart.y;
		if (moved && g.view == ViewList)
		{
			if (g.marqueePoint.x < list.left + edge) dx = -1;
			else if (g.marqueePoint.x > list.right - edge) dx = 1;
		}
		else if (moved)
		{
			int top = list.top + HeaderH();
			if (g.marqueePoint.y < top + edge) dy = -1;
			else if (g.marqueePoint.y > list.bottom - edge) dy = 1;
		}
	}
	g.marqueeScrollX = dx;
	g.marqueeScrollY = dy;
	if (!hwnd) return;
	if (dx || dy) SetTimer(hwnd, kTimerMarquee, 40, nullptr);
	else KillTimer(hwnd, kTimerMarquee);
}

// 框选拖动只刷新受影响的区域：被框到的条目 + 橡皮筋本身的前后两个矩形。
// 只刷条目是不够的 —— 橡皮筋在空白处的旧痕迹没人擦，看起来就是框停在原地不动。
static RECT MarqueeDirtyRect(const RECT& before, const RECT& after)
{
	RECT list = ListRect();
	RECT dirty{};
	bool any = false;
	auto add = [&](const RECT& r)
	{
		if (r.right <= r.left || r.bottom <= r.top) return;
		RECT box{};
		if (!IntersectRect(&box, &r, &list)) return;
		if (!any) { dirty = box; any = true; }
		else UnionRect(&dirty, &dirty, &box);
	};
	for (int vi = 0; vi < (int)g.visible.size(); ++vi)
	{
		RECT item = ItemRect(vi);
		RECT hit{};
		bool touched = false;
		if (before.right > before.left && IntersectRect(&hit, &item, &before)) touched = true;
		if (!touched && after.right > after.left && IntersectRect(&hit, &item, &after)) touched = true;
		if (touched) add(item);
	}
	add(before);
	add(after);
	if (!any) return RECT{};
	return dirty;
}

void UpdateMarquee(HWND hwnd, POINT pt)
{
	RECT previous = g.marqueeRect;
	g.marqueePoint = pt;
	g.marqueeRect = MarqueeRect(g.marqueeStart, pt);

	size_t count = g.entries.size();
	if (g.marqueeAdd)
	{
		if (g.marqueeBase.size() != count) g.marqueeBase.assign(count, 0);
		g.sel = g.marqueeBase;
	}
	else
	{
		g.sel.assign(count, 0);
	}

	int first = -1;
	for (int vi = 0; vi < (int)g.visible.size(); ++vi)
	{
		int entry = g.visible[vi];
		if (entry < 0 || entry >= (int)g.sel.size()) continue;
		bool hit = false;
		if (g.view == ViewList || g.view == ViewDetails)
		{
			RECT item = ItemRect(vi);
			RECT overlap{};
			if (IntersectRect(&overlap, &item, &g.marqueeRect))
				hit = HitListItemContent(vi, g.marqueeRect);
		}
		else
		{
			RECT item = ItemRect(vi);
			RECT overlap{};
			hit = IntersectRect(&overlap, &item, &g.marqueeRect) != FALSE;
		}
		if (!hit) continue;
		g.sel[entry] = 1;
		if (first < 0) first = entry;
	}

	if (first >= 0)
	{
		g.lead = first;
		g.anchor = first;
	}
	else if (!g.marqueeAdd)
	{
		g.lead = -1;
		g.anchor = -1;
	}
	UpdateMarqueeScroll(hwnd);
	if (hwnd)
	{
		RECT dirty = MarqueeDirtyRect(previous, g.marqueeRect);
		if (dirty.right > dirty.left) InvalidateClientRect(&dirty);
		else InvalidateAll();
	}
}

void StartMarquee(HWND hwnd, POINT pt, bool add)
{
	g.marqueeActive = true;
	g.marqueeStart = pt;
	g.marqueeAdd = add;
	if (add)
	{
		g.marqueeBase = g.sel;
		if (g.marqueeBase.size() != g.entries.size())
			g.marqueeBase.assign(g.entries.size(), 0);
	}
	else
	{
		g.marqueeBase.clear();
		ClearSelection();
		// 取消原有选中必须让整块列表重画一次：框选起点的局部失效只有 1×1，
		// 不重画的话旧高亮会一直留到鼠标移过去为止。
		if (hwnd) InvalidateAll();
	}
	if (hwnd) SetCapture(hwnd);
	UpdateMarquee(hwnd, pt);
}

void EndMarquee(HWND hwnd)
{
	if (!g.marqueeActive) return;
	RECT last = g.marqueeRect;
	RECT dirty = MarqueeDirtyRect(last, last);
	g.marqueeActive = false;
	g.marqueeRect = RECT{};
	g.marqueeBase.clear();
	g.marqueeAdd = false;
	g.marqueeScrollX = 0;
	g.marqueeScrollY = 0;
	if (hwnd)
	{
		KillTimer(hwnd, kTimerMarquee);
		if (dirty.right > dirty.left) InvalidateClientRect(&dirty);
		else InvalidateAll();
	}
}

void TickMarquee(HWND hwnd)
{
	if (!g.marqueeActive) return;
	if (g.view == ViewList)
	{
		if (g.marqueeScrollX)
			ScrollListX(g.marqueeScrollX * S(26));
	}
	else if (g.marqueeScrollY)
	{
		int step = (IconViewMode()) ? CellH() / 3 : RowH();
		if (step < S(6)) step = S(6);
		ScrollList(g.marqueeScrollY * step);
	}
	UpdateMarquee(hwnd, g.marqueePoint);
}
