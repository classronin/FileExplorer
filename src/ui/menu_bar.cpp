#include "ui/ui.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <cstdio>

// 三个菜单整体居中于菜单栏；窄窗口时退化为左侧 10 DIP，不压到窗口按钮区。
static int MenuStartX()
{
	RECT rc = MenuBarRect();
	int total = 3 * S(64);
	int x = (rc.right - total) / 2;
	if (x < S(10)) x = S(10);
	return x;
}

RECT MenuItemRect(int index)
{
	int top = TitleH();
	int left = MenuStartX() + index * S(64);
	return RECT{ left, top + S(3), left + S(64), top + MenuH() - S(3) };
}

int MenuIndexAt(POINT pt)
{
	if (pt.y < TitleH() || pt.y >= TitleH() + MenuH()) return -1;
	for (int i = 0; i < 3; ++i)
	{
		RECT item = MenuItemRect(i);
		if (pt.x >= item.left && pt.x < item.right) return i;
	}
	return -1;
}

void DrawMenuBar(HDC dc)
{
	RECT rc = MenuBarRect();
	Fill(dc, rc, g.cChrome);

	const wchar_t* labels[3] = { L"查看", L"设置", L"作者" };
	for (int i = 0; i < 3; ++i)
	{
		RECT item = MenuItemRect(i);
		bool active = MenuOpen() && g.hoverMenu == i;
		if (g.hoverMenu == i || active)
			RoundFill(dc, item, S(3), active ? g.cHover : g.cHover);
		Text(dc, labels[i], item, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	}
}

