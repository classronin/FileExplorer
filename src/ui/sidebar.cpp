#include "ui/ui.h"
#include "ui/pane.h"
#include "ui/popup_state.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <cstdio>

RECT SidebarItemRect(int index)
{
	RECT sidebar = SidebarRect();
	// 滚动条是面板右缘一块 22px 的实心底板（Bookmark 同款），标签行让出这块宽度。
	int gutter = SidebarScrollVisible() ? SidebarScrollWidth() : 0;
	int top = sidebar.top + S(8) + index * TabRowH() - g.sidebarScroll;
	return RECT{ sidebar.left + S(6), top, sidebar.right - S(6) - gutter, top + TabRowH() };
}

static int SidebarContentH()
{
	return S(8) + (int)g.tabs.size() * TabRowH() + S(8);
}

int SidebarScrollWidth()
{
	return S(22);
}

bool SidebarScrollVisible()
{
	RECT sidebar = SidebarRect();
	return SidebarContentH() > sidebar.bottom - sidebar.top;
}

// 滑块高度：轨道与内容成比例的平方关系（Bookmark: height*height/content），
// 最小 S(32)，保证再长的列表也抓得住。
static int SidebarThumbHeight(int track, int content)
{
	return (std::max)(S(32), track * track / (std::max)(1, content));
}

// 滑块顶部（客户区 y）。拖动期间以像素位置为准，其余时候由滚动量反算。
// 像素值只在"拖动中"有效：捕获丢了/按键松了但状态没收拾干净时，
// 绝不能拿一个过期的像素值去画滑块（否则滑块会停在半空）。
static int SidebarThumbTop()
{
	RECT sidebar = SidebarRect();
	int track = sidebar.bottom - sidebar.top;
	int content = SidebarContentH();
	int thumb = SidebarThumbHeight(track, content);
	if (g.sidebarScrollDrag && g.sidebarScrollThumbY >= 0) return g.sidebarScrollThumbY;
	int maxScroll = (std::max)(1, content - track);
	int travel = track - thumb;
	if (travel <= 0) return sidebar.top;
	return sidebar.top + travel * g.sidebarScroll / maxScroll;
}

bool OverSidebarScrollbar(POINT pt)
{
	if (!SidebarScrollVisible()) return false;
	RECT sidebar = SidebarRect();
	// 和绘制的板子同一个左边界（右缘 1px 是面板分隔线，不归滑块）。
	int left = sidebar.right - 1 - SidebarScrollWidth();
	return pt.x >= left && pt.x < sidebar.right - 1
		&& pt.y >= sidebar.top && pt.y < sidebar.bottom;
}

void DragSidebarScroll(POINT pt)
{
	if (!g.sidebarScrollDrag) return;
	// 硬闸：左键没有物理按住就什么也不做，并且当场收尾。
	// 这条是"不按住也会跟着光标走"的根：状态机不能只信消息流，
	// 消息可能因为捕获丢失（点到别的窗口、系统菜单、Alt+Tab）漏掉一次抬手。
	if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0)
	{
		EndSidebarScrollDrag();
		return;
	}
	RECT sidebar = SidebarRect();
	int track = sidebar.bottom - sidebar.top;
	int content = SidebarContentH();
	int thumb = SidebarThumbHeight(track, content);
	int travel = track - thumb;
	int maxScroll = (std::max)(1, content - track);
	int y = pt.y - sidebar.top - g.sidebarScrollGrab;
	if (y < 0) y = 0;
	if (y > travel) y = travel;
	int beforeScroll = g.sidebarScroll;
	int beforeThumb = g.sidebarScrollThumbY;
	g.sidebarScrollThumbY = sidebar.top + y;
	g.sidebarScroll = travel > 0 ? MulDiv(y, maxScroll, travel) : 0;
	if ((g.sidebarScroll != beforeScroll || g.sidebarScrollThumbY != beforeThumb) && g.hwnd) { RECT side = SidebarRect(); InvalidateClientRect(&side); }
}

void BeginSidebarScrollDrag(POINT pt)
{
	RECT sidebar = SidebarRect();
	int track = sidebar.bottom - sidebar.top;
	int thumb = SidebarThumbHeight(track, SidebarContentH());
	int thumbTop = SidebarThumbTop();
	// 按在滑块上：记下抓取偏移，不跳；按在空档：滑块中心立刻对准光标。
	if (pt.y >= thumbTop && pt.y < thumbTop + thumb) g.sidebarScrollGrab = pt.y - thumbTop;
	else g.sidebarScrollGrab = thumb / 2;
	g.sidebarScrollDrag = true;
	DragSidebarScroll(pt);
}

void EndSidebarScrollDrag()
{
	if (!g.sidebarScrollDrag) return;
	g.sidebarScrollDrag = false;
	// 回到"由滚动量反算"：拖动时已经把滚动量按滑块像素算好了，两者一致。
	g.sidebarScrollThumbY = -1;
	if (g.hwnd)
	{
		RECT side = SidebarRect();
		InvalidateClientRect(&side);
	}
}

void ClampSidebarScroll()
{
	RECT sidebar = SidebarRect();
	int viewport = sidebar.bottom - sidebar.top;
	int maxScroll = SidebarContentH() - viewport;
	if (maxScroll < 0) maxScroll = 0;
	if (g.sidebarScroll > maxScroll) g.sidebarScroll = maxScroll;
	if (g.sidebarScroll < 0) g.sidebarScroll = 0;
}

void ScrollSidebar(int delta)
{
	// 拖动期间不接滚轮：两条路径同时改 sidebarScroll，滑块会被撕开。
	if (g.sidebarScrollDrag) return;
	int before = g.sidebarScroll;
	g.sidebarScroll += delta;
	ClampSidebarScroll();
	// 滚动量变了，任何遗留的像素锚点都作废（滑块位置回到由滚动量反算）。
	if (g.sidebarScroll != before)
	{
		g.sidebarScrollThumbY = -1;
		if (g.hwnd)
		{
			RECT side = SidebarRect();
			InvalidateClientRect(&side);
		}
	}
}

void EnsureSidebarVisible(int index)
{
	if (index < 0 || index >= (int)g.tabs.size()) return;
	RECT sidebar = SidebarRect();
	int viewport = sidebar.bottom - sidebar.top;
	int top = S(8) + index * TabRowH();
	int bottom = top + TabRowH();
	if (top < g.sidebarScroll) g.sidebarScroll = top;
	else if (bottom > g.sidebarScroll + viewport) g.sidebarScroll = bottom - viewport;
	ClampSidebarScroll();
}

int SidebarTabAt(POINT pt)
{
	RECT sidebar = SidebarRect();
	if (pt.x < sidebar.left || pt.x >= sidebar.right || pt.y < sidebar.top || pt.y >= sidebar.bottom)
		return -1;
	// 滚动条那块板子盖在标签行上：它下面那一行不算悬停，也不算可点。
	// 不这么挡的话，光标在板子上上下走会一路点亮被板子盖住的标签，重画还白烧 CPU。
	if (OverSidebarScrollbar(pt)) return -1;
	ClampSidebarScroll();
	int relative = pt.y - sidebar.top - S(8) + g.sidebarScroll;
	if (relative < 0) return -1;
	int index = relative / TabRowH();
	if (index < 0 || index >= (int)g.tabs.size()) return -1;
	return index;
}

int SidebarCloseAt(POINT pt)
{
	int index = SidebarTabAt(pt);
	if (index < 0 || g.tabs[index].locked) return -1;
	RECT box = SidebarItemRect(index);
	if (pt.x >= box.right - S(24) && pt.x < box.right) return index;
	return -1;
}

int SidebarSlotAt(POINT pt)
{
	RECT sidebar = SidebarRect();
	ClampSidebarScroll();
	int relative = pt.y - sidebar.top - S(8) + g.sidebarScroll;
	int slot = (relative + TabRowH() / 2) / TabRowH();
	if (slot < 0) slot = 0;
	if (slot > (int)g.tabs.size()) slot = (int)g.tabs.size();
	return slot;
}

// ---------------------------------------------------------------------------
//  Hover
// ---------------------------------------------------------------------------

void DrawSidebar(HDC dc)
{
	RECT rc = SidebarRect();
	Fill(dc, rc, g.cBg);
	Line(dc, rc.right - 1, rc.top, rc.right - 1, rc.bottom, g.cBorder);

	ClampSidebarScroll();
	int saved = SaveDC(dc);
	IntersectClipRect(dc, rc.left, rc.top, rc.right, rc.bottom);

	for (int i = 0; i < (int)g.tabs.size(); ++i)
	{
		RECT box = SidebarItemRect(i);
		if (box.bottom <= rc.top || box.top >= rc.bottom) continue;
		bool selected = i == g.tab;
		bool hover = i == g.hoverTab;

		if (selected) Fill(dc, box, g.cSurface);
		else if (hover) Fill(dc, box, g.cHover);
		if (i == g.dropTab) Fill(dc, box, Mix(g.cSurface, g.cAccent, 22));
		if (selected) Fill(dc, RECT{ box.left, box.top + S(6), box.left + S(3), box.bottom - S(6) }, g.cAccent);
		if (i == g.dropTab) Frame(dc, box, g.cAccent);

		RECT textRect{ box.left + S(12), box.top, box.right - S(30), box.bottom };
		// 正在编辑这一个标签的备注时，名字那段先让位给输入框（第 154 条）。
		if (!(g.inlineTabRemark && g.inlineTarget == i))
		{
			HFONT font = selected ? g.fontBold : g.fontUi;
			if (!g.tabs[i].remark.empty())
			{
				// 备注排在标签名前面，颜色和标签名一样（深色主题白、浅色主题黑），
				// 不用灰色压一档：那样在两种主题下都发灰，看着像禁用文字（第 155 条）。
				SIZE measured = MeasureText(g.tabs[i].remark, font);
				int available = textRect.right - textRect.left;
				int width = (std::min)((int)measured.cx, available);
				RECT remarkRect{ textRect.left, textRect.top, textRect.left + width, textRect.bottom };
				Text(dc, g.tabs[i].remark, remarkRect, g.cText, font,
					DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
				textRect.left += width;
				if (textRect.left + S(6) < textRect.right) textRect.left += S(6);
			}
			Text(dc, g.tabs[i].name, textRect, g.cText, font,
				DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
		}

		RECT iconBox{ box.right - S(24), box.top + (TabRowH() - S(12)) / 2, box.right - S(12), box.top + (TabRowH() + S(12)) / 2 };
		if (g.tabs[i].locked || g.tabs[i].lockPath)
			DrawLock(dc, iconBox, g.cDim);
		else
		{
			// 关闭叉号常驻（第 130 条）。以前只在光标正压在叉上时才画，
			// 常态等于"这一行没有关闭按钮"——用户的描述就是"和面板一个色，看不见"。
			// 常态色取"主文字色按行底色混 52%"：选中的白底行、未选的深底行、
			// 悬停行三种底色上都够看清，又不会抢标签名。
			const bool closeHot = hover && g.hoverTabClose == i;
			const COLORREF rowBg = selected ? g.cSurface : (hover ? g.cHover : g.cBg);
			if (closeHot)
			{
				// 悬停时垫一块比图标大 2px 的圆角小方块（资源管理器的标签叉号就是这种垫底），
				// 再换成主文字色，光标压在哪儿一眼能看到。
				RECT chip{ iconBox.left - S(2), iconBox.top - S(2),
					iconBox.right + S(2), iconBox.bottom + S(2) };
				RoundFill(dc, chip, S(3), Mix(rowBg, g.cText, 16));
			}
			DrawWindowGlyph(dc, iconBox, 3, closeHot ? g.cText : Mix(g.cText, rowBg, 52));
		}
	}

	// 标签备注的输入框就画在标签行上（和列表里的内联重命名同一套编辑状态）。
	DrawTabRemark(dc);

	// 滚动条：面板右缘一块实心底板 + 滑块，画在标签面板自己的绘制里
	// （参考 E:\GitHub\C\Bookmark\src\bookmark_app.cpp 的 DrawScrollThumb / DragScrollBar：
	//  底板用面板同一个底色，滑块用主文字色按 92% 混合，拖动时滑块顶部由像素位置直接决定）。
	if (SidebarScrollVisible())
	{
		int width = SidebarScrollWidth();
		// 右缘那 1px 是面板自己的分隔线（上面刚画过），板子停在它左边，别把线盖掉。
		// 变量别叫 panel：ui/popup_state.h 里有个全局 panel（右键菜单状态），叫同名会 C4459。
		RECT board{ rc.right - 1 - width, rc.top, rc.right - 1, rc.bottom };
		Fill(dc, board, g.cBg);

		int track = rc.bottom - rc.top;
		int content = SidebarContentH();
		int thumb = SidebarThumbHeight(track, content);
		int y = SidebarThumbTop();
		if (y > rc.bottom - thumb) y = rc.bottom - thumb;
		if (y < rc.top) y = rc.top;

		RECT bar{ board.left + S(6), y, board.right - S(6), y + thumb };
		// 悬停只提亮，不动位置——实体滚动条也是这样：光标压上去滑块不跳。
		bool hot = g.sidebarScrollDrag || g.hoverSidebarScroll;
		Fill(dc, bar, hot ? Mix(g.cBg, g.cText, 58) : Mix(g.cBg, g.cDim, 92));
	}

	RestoreDC(dc, saved);

	if (g.dragTabActive)
	{
		RECT sidebar = SidebarRect();
		int y = sidebar.top + S(8) + g.dropSlot * TabRowH() - g.sidebarScroll;
		Fill(dc, RECT{ sidebar.left + S(4), y - S(1), sidebar.right - S(4), y + S(1) }, g.cAccent);

		if (g.dragTab >= 0 && g.dragTab < (int)g.tabs.size())
		{
			RECT ghost{ g.dragPoint.x + S(12), g.dragPoint.y + S(6),
				g.dragPoint.x + S(172), g.dragPoint.y + S(32) };
			RoundFill(dc, ghost, S(4), Mix(g.cSurface, g.cAccent, 28));
			Frame(dc, ghost, g.cAccent);
			RECT text{ ghost.left + S(8), ghost.top, ghost.right - S(8), ghost.bottom };
			Text(dc, g.tabs[g.dragTab].name, text, g.cText, g.fontUi,
				DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
		}
	}
}

