#include "ui/ui.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <cstdio>

int TitleButtonAt(POINT pt)
{
	if (pt.y < 0 || pt.y >= TitleH()) return -1;
	RECT rc = ClientRect();
	int width = S(46);
	int index = -1;
	if (pt.x >= rc.right - width && pt.x < rc.right) index = 2;
	else if (pt.x >= rc.right - width * 2 && pt.x < rc.right - width) index = 1;
	else if (pt.x >= rc.right - width * 3 && pt.x < rc.right - width * 2) index = 0;
	return index;
}

void DrawTitle(HDC dc)
{
	RECT rc = TitleRect();
	Fill(dc, rc, g.cChrome);
	Line(dc, 0, rc.bottom - 1, rc.right, rc.bottom - 1, g.cBorder);

	int iconSize = S(16);
	if (g.iconSmall)
		DrawIconEx(dc, S(12), (TitleH() - iconSize) / 2, g.iconSmall, iconSize, iconSize, 0, nullptr, DI_NORMAL);

	int buttonsLeft = rc.right - S(46) * 3;
	RECT textRect{ S(36), 0, buttonsLeft - S(8), rc.bottom };
	// 标题固定写程序名：路径在地址栏里已经有了，标题再画一遍只是重复排版。
	Text(dc, kAppTitle, textRect, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_PATH_ELLIPSIS);

	for (int i = 0; i < 3; ++i)
	{
		RECT box{ rc.right - S(46) * (3 - i), 0, rc.right - S(46) * (2 - i), rc.bottom };
		bool hover = g.hoverTitle == i;
		if (hover)
		{
			COLORREF color = (i == 2) ? RGB(232, 17, 35) : g.cHover;
			Fill(dc, box, color);
		}
		COLORREF glyph = (hover && i == 2) ? RGB(255, 255, 255) : g.cText;
		int kind = (i == 2) ? 3 : ((i == 1 && g.maximized) ? 2 : i);
		DrawWindowGlyph(dc, box, kind, glyph);
	}
}

