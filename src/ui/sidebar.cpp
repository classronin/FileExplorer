#include "ui/ui.h"
#include "ui/pane.h"
#include "ui/popup_state.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <functional>
#include <cstdio>

// 面板行表（第 166 / 171 条）：
//   组头 → 未折叠组里的标签（每个标签下面挂着它自己的目录树）→ 顶层标签。
// 屏幕行（行号）、标签下标（g.tabs）、目录路径（g.dirNodes）三者不混。
// 行表是这三者的纯派生结果，按"影响行数与顺序的量"缓存；绘制、命中、拖动、滚动读同一份。
namespace
{
std::vector<SidebarRowRef> s_rows;
size_t s_rowsKey = 0;
bool s_rowsValid = false;

size_t SidebarRowsKey()
{
	// 简易混合（FNV 型），只求"变了就变"，不求抗碰撞。
	size_t key = 1469598103934665603ull;
	auto mix = [&key](size_t value)
	{
		key ^= value;
		key *= 1099511628211ull;
	};
	mix(g.tabs.size());
	mix(g.tabGroups.size());
	for (const TabGroup& group : g.tabGroups) mix(group.collapsed ? 1u : 2u);
	for (const Tab& tab : g.tabs)
	{
		mix((size_t)(tab.group + 2));
		mix(std::hash<std::wstring>{}(tab.treeRoot));
	}
	// 树节点的展开态与内容版本（第 171 条）：多一层就多一批行，键必须跟着变。
	for (const auto& pair : g.dirNodes)
	{
		mix(std::hash<std::wstring>{}(pair.first));
		mix(pair.second.open ? 3u : 5u);
		mix((size_t)pair.second.revision);
	}
	return key;
}

// 把某个目录下面的行按层展开写进行表（递归，深度受 tree.cpp 的上限约束）。
void AppendDirRows(int tab, const std::wstring& dir, int depth)
{
	if (tab < 0 || tab >= (int)g.tabs.size() || depth > 64) return;
	DirNode* node = FindDirNode(dir);
	if (!node || !node->open) return;
	for (const std::wstring& child : node->children)
	{
		SidebarRowRef row;
		row.group = g.tabs[tab].group;
		row.tab = tab;
		row.path = child;
		row.depth = depth;
		s_rows.push_back(row);
		AppendDirRows(tab, child, depth + 1);
	}
}
}

const std::vector<SidebarRowRef>& SidebarRows()
{
	const size_t key = SidebarRowsKey();
	if (s_rowsValid && key == s_rowsKey) return s_rows;
	s_rowsValid = true;
	s_rowsKey = key;

	std::vector<SidebarRowRef>& rows = s_rows;
	rows.clear();
	auto addTab = [&rows](int index)
	{
		SidebarRowRef row;
		row.group = g.tabs[index].group;
		row.tab = index;
		row.isTab = true;
		rows.push_back(row);
		// 树根是钉住的那个目录（第 169 条）：进到子目录里，树还是从根展开的那一棵。
		const std::wstring& root = g.tabs[index].treeRoot.empty() ? g.tabs[index].path : g.tabs[index].treeRoot;
		if (!IsDrivesPath(root))
		{
			// 拼行表时先问一句"根目录这层有没有子目录"（一次 FindFirstFileExW，结果缓存进节点）：
			// 箭头只在真有下一层时才画，空目录不出现假箭头（第 173 条）。
			EnsureDirProbed(root);
			AppendDirRows(index, root, 1);
		}
	};
	for (int gi = 0; gi < (int)g.tabGroups.size(); ++gi)
	{
		SidebarRowRef header;
		header.group = gi;
		rows.push_back(header);
		if (g.tabGroups[gi].collapsed) continue;
		for (int i = 0; i < (int)g.tabs.size(); ++i)
		{
			if (g.tabs[i].group != gi) continue;
			addTab(i);
		}
	}
	for (int i = 0; i < (int)g.tabs.size(); ++i)
	{
		const int group = g.tabs[i].group;
		if (group >= 0 && group < (int)g.tabGroups.size()) continue;   // 已在组里
		addTab(i);
	}
	return rows;
}

int SidebarRowOfTab(int tabIndex)
{
	const std::vector<SidebarRowRef>& rows = SidebarRows();
	for (int r = 0; r < (int)rows.size(); ++r)
	{
		if (rows[r].isTab && rows[r].tab == tabIndex) return r;
	}
	return -1;
}

int SidebarRowOfGroup(int groupIndex)
{
	const std::vector<SidebarRowRef>& rows = SidebarRows();
	for (int r = 0; r < (int)rows.size(); ++r)
	{
		if (!rows[r].isTab && rows[r].path.empty() && rows[r].group == groupIndex) return r;
	}
	return -1;
}

// 一行多高：现在所有行等高（标签行两行文字的方案已撤掉，见 172.5）。
// 几何仍按"逐行累加"算，将来某类行再想变高不用重写 SidebarItemRect / RowAt / SlotAt。
static int SidebarRowH(const SidebarRowRef& row)
{
	(void)row;
	return TabRowH();
}

RECT SidebarItemRect(int rowIndex)
{
	RECT sidebar = SidebarRect();
	// 滚动条是面板右缘一块 22px 的实心底板（Bookmark 同款），标签行让出这块宽度。
	int gutter = SidebarScrollVisible() ? SidebarScrollWidth() : 0;
	const std::vector<SidebarRowRef>& rows = SidebarRows();
	if (rows.empty()) return RECT{ sidebar.left + S(6), sidebar.top + S(8), sidebar.right - S(6) - gutter,
		sidebar.top + S(8) };
	if (rowIndex < 0) rowIndex = 0;
	if (rowIndex >= (int)rows.size()) rowIndex = (int)rows.size() - 1;
	int top = sidebar.top + S(8) - g.sidebarScroll;
	for (int i = 0; i < rowIndex; ++i) top += SidebarRowH(rows[i]);
	return RECT{ sidebar.left + S(6), top, sidebar.right - S(6) - gutter, top + SidebarRowH(rows[rowIndex]) };
}

// 第 slot 条行的上沿（客户区 y）。拖动插入线按它画（第 172 条：不等高）。
static int SidebarSlotTop(int slot)
{
	RECT sidebar = SidebarRect();
	const std::vector<SidebarRowRef>& rows = SidebarRows();
	if (slot < 0) slot = 0;
	if (slot > (int)rows.size()) slot = (int)rows.size();
	int top = sidebar.top + S(8) - g.sidebarScroll;
	for (int i = 0; i < slot; ++i) top += SidebarRowH(rows[i]);
	return top;
}

static int SidebarContentH()
{
	const std::vector<SidebarRowRef>& rows = SidebarRows();
	int total = S(8) + S(8);
	for (const SidebarRowRef& row : rows) total += SidebarRowH(row);
	return total;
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

void EnsureSidebarVisible(int tabIndex)
{
	if (tabIndex < 0 || tabIndex >= (int)g.tabs.size()) return;
	const int index = SidebarRowOfTab(tabIndex);
	if (index < 0) return;   // 折叠的组里：自己不滚，等展开再看
	RECT sidebar = SidebarRect();
	int viewport = sidebar.bottom - sidebar.top;
	RECT box = SidebarItemRect(index);
	int top = box.top - sidebar.top;
	int bottom = box.bottom - sidebar.top;
	if (top < g.sidebarScroll) g.sidebarScroll = top;
	else if (bottom > g.sidebarScroll + viewport) g.sidebarScroll = bottom - viewport;
	ClampSidebarScroll();
}

int SidebarRowAt(POINT pt)
{
	RECT sidebar = SidebarRect();
	if (pt.x < sidebar.left || pt.x >= sidebar.right || pt.y < sidebar.top || pt.y >= sidebar.bottom)
		return -1;
	// 滚动条那块板子盖在行上：它下面那一行不算悬停，也不算可点。
	if (OverSidebarScrollbar(pt)) return -1;
	ClampSidebarScroll();
	int relative = pt.y - sidebar.top - S(8) + g.sidebarScroll;
	if (relative < 0) return -1;
	// 行不等高（第 172 条）：从上往下累加，落在哪一行就是哪一行。
	const std::vector<SidebarRowRef>& rows = SidebarRows();
	for (int i = 0; i < (int)rows.size(); ++i)
	{
		const int h = SidebarRowH(rows[i]);
		if (relative < h) return i;
		relative -= h;
	}
	return -1;
}

int SidebarTabAt(POINT pt)
{
	const int row = SidebarRowAt(pt);
	if (row < 0) return -1;
	const SidebarRowRef& item = SidebarRows()[row];
	return item.isTab ? item.tab : -1;   // 目录行不是标签（第 171 条）
}

// 标签根目录有没有箭头：只有虚拟"计算机"页没有（它下面没有可展开的目录子项），
// 其余一律有——**空目录也画 `>`**，点下去无反应即可（第 178 条：按钮不能凭空消失）。
static bool TabExpandable(int tabIndex)
{
	if (tabIndex < 0 || tabIndex >= (int)g.tabs.size()) return false;
	const std::wstring& root = g.tabs[tabIndex].treeRoot.empty() ? g.tabs[tabIndex].path : g.tabs[tabIndex].treeRoot;
	if (root.empty() || IsDrivesPath(root)) return false;
	return true;
}

static bool RowHasArrow(const SidebarRowRef& row)
{
	// 组头行既不是标签、也没有路径：它只有自己的折叠箭头，由分组那一支单独画。
	if (!row.isTab && row.path.empty()) return false;
	if (row.isTab) return TabExpandable(row.tab);
	return true;   // 目录行永远有 `>`/`∨`，空目录也一样（第 178 条）
}

// 缩进：组内 +S(26)，每深一层 +S(14)。箭头永远是这一行的最左边那个槽，
// 文字跟在箭头槽后面（第 171 条起目录行不再画文件夹图标，只有箭头 + 名字）。
static int RowBase(const SidebarRowRef& row)
{
	return row.group >= 0 ? S(26) : S(12);
}

static int RowArrowLeft(const SidebarRowRef& row)
{
	int x = RowBase(row);
	// 第 1 层子目录的箭头落在父标签文字的起点上，文字再比父行多缩进一格。
	if (row.depth > 0) x += row.depth * S(14);
	return x;
}

static int RowTextLeft(const SidebarRowRef& row)
{
	const int x = RowArrowLeft(row);
	// 箭头槽 14px + 间距 6px = 文字从 20px 起（第 178 条：原来紧贴箭头，看着挤）。
	// 箭头可点区仍然是箭头自己那 14px，中间 6px 落在行上算行本身，不会变成死区。
	if (row.depth > 0) return x + S(20);   // 只有箭头槽 + 间距
	return RowHasArrow(row) ? x + S(20) : x;
}

int SidebarExpandRowAt(POINT pt)
{
	const int row = SidebarRowAt(pt);
	if (row < 0) return -1;
	const SidebarRowRef& item = SidebarRows()[row];
	if (!RowHasArrow(item)) return -1;
	RECT box = SidebarItemRect(row);
	const int left = box.left + RowArrowLeft(item);
	if (pt.x >= left && pt.x < left + S(14)) return row;
	return -1;
}

int SidebarFolderAt(POINT pt, std::wstring& folder)
{
	folder.clear();
	const int row = SidebarRowAt(pt);
	if (row < 0) return -1;
	const SidebarRowRef& item = SidebarRows()[row];
	if (item.path.empty() || item.tab < 0 || item.tab >= (int)g.tabs.size()) return -1;
	folder = item.path;
	return item.tab;
}

int SidebarGroupAt(POINT pt)
{
	const int row = SidebarRowAt(pt);
	if (row < 0) return -1;
	const SidebarRowRef& item = SidebarRows()[row];
	if (item.isTab || !item.path.empty()) return -1;   // 目录行不是组头（第 171 条）
	return item.group;
}

int SidebarCloseAt(POINT pt)
{
	const int index = SidebarTabAt(pt);
	if (index < 0 || g.tabs[index].locked) return -1;
	const int row = SidebarRowOfTab(index);
	if (row < 0) return -1;
	RECT box = SidebarItemRect(row);
	if (pt.x >= box.right - S(24) && pt.x < box.right) return index;
	return -1;
}

int SidebarSlotAt(POINT pt)
{
	RECT sidebar = SidebarRect();
	ClampSidebarScroll();
	int relative = pt.y - sidebar.top - S(8) + g.sidebarScroll;
	if (relative <= 0) return 0;
	// 插入位按"行中点"算（第 172 条：行不等高，不能拿固定行高除）。
	const std::vector<SidebarRowRef>& rows = SidebarRows();
	for (int i = 0; i < (int)rows.size(); ++i)
	{
		const int h = SidebarRowH(rows[i]);
		if (relative < h / 2) return i;
		relative -= h;
	}
	return (int)rows.size();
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

	const std::vector<SidebarRowRef>& rows = SidebarRows();
	for (int r = 0; r < (int)rows.size(); ++r)
	{
		RECT box = SidebarItemRect(r);
		if (box.bottom <= rc.top || box.top >= rc.bottom) continue;
		const SidebarRowRef& item = rows[r];

		// 分组头（第 166 条）：折叠箭头 + 粗体组名 + 标签数量，没有关闭叉、没有锁。
		// 组头行是"组下标有效 + 没有路径"；目录行有这个组的组号但没有组头该有的东西。
		if (!item.isTab && item.path.empty() && item.group >= 0)
		{
			const int gi = item.group;
			if (gi >= (int)g.tabGroups.size()) continue;
			if (gi == g.hoverGroup) Fill(dc, box, g.cHover);
			int count = 0;
			for (const Tab& tab : g.tabs)
			{
				if (tab.group == gi) ++count;
			}
			// 折叠时是 ">"，展开时是 "v"（DrawChevron: 1=右, 2=下）。
			RECT arrow{ box.left + S(8), box.top, box.left + S(22), box.bottom };
			DrawChevron(dc, arrow, g.tabGroups[gi].collapsed ? 1 : 3, g.cText, true);
			std::wstring label = g.tabGroups[gi].name;
			if (count > 0) label += L" (" + std::to_wstring(count) + L")";
			RECT groupText{ box.left + S(26), box.top, box.right - S(8), box.bottom };
			// 正在改这一组的名字时，名字让位给输入框（同标签备注）。
			if (!(g.inlineTabGroup && g.inlineTarget == gi))
			{
				Text(dc, label, groupText, g.cText, g.fontBold,
					DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			}
			continue;
		}

		const int i = item.tab;
		if (i < 0 || i >= (int)g.tabs.size()) continue;

		// 目录行（第 171 条）：不是标签，不画选中条、关闭叉和锁，也不画文件夹图标。
		// 只画"箭头 + 名字"；它正好是这个标签当前所在目录时给一块底色。
		if (!item.isTab)
		{
			const bool here = i == g.tab && _wcsicmp(item.path.c_str(), g.path.c_str()) == 0;
			// 选中态要"亮"（第 171 条手测：深色主题下 cSurface 与面板底色只差 9 级，看着像没选中）。
			// 用列表同一套选中色（cSelect = 面板底混强调色），再配粗体，深/浅两种主题都站得住。
			if (here) Fill(dc, box, g.cSelect);
			const int arrowLeft = box.left + RowArrowLeft(item);
			if (RowHasArrow(item))
			{
				DirNode* node = FindDirNode(item.path);
				RECT arrow{ arrowLeft, box.top, arrowLeft + S(14), box.bottom };
				// 收起 ">"、展开 "∨"：方向和资源管理器一致。
				DrawChevron(dc, arrow, node && node->open ? 3 : 1,
					here ? g.cText : Mix(g.cText, g.cDim, 45), true);
			}
			RECT childText{ box.left + RowTextLeft(item), box.top, box.right - S(10), box.bottom };
			Text(dc, LeafLabel(item.path), childText,
				here ? g.cText : Mix(g.cText, g.cDim, 45), here ? g.fontBold : g.fontUi,
				DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			continue;
		}

		// 标签行：一行文字（备注 + 名称）。第 172 条试过第二行写路径，用户要求撤掉（172.5）。
		// 当前标签且停在根目录时整行高亮；进到别处高亮让给目录行，这里只留左侧那条竖线。
		const std::wstring& root = g.tabs[i].treeRoot.empty() ? g.tabs[i].path : g.tabs[i].treeRoot;
		const bool atRoot = _wcsicmp(g.tabs[i].path.c_str(), root.c_str()) == 0;
		bool selected = i == g.tab && atRoot;
		bool active = i == g.tab;
		bool hover = i == g.hoverTab;

		if (selected) Fill(dc, box, g.cSurface);
		else if (hover) Fill(dc, box, g.cHover);
		if (i == g.dropTab) Fill(dc, box, Mix(g.cSurface, g.cAccent, 22));
		if (active) Fill(dc, RECT{ box.left, box.top + S(6), box.left + S(3), box.bottom - S(6) }, g.cAccent);
		if (i == g.dropTab) Frame(dc, box, g.cAccent);

		const int arrowLeft = box.left + RowArrowLeft(item);
		if (RowHasArrow(item))
		{
			// 收起 ">"、展开 "∨"，和分组头同一个画法。
			DirNode* node = FindDirNode(root);
			RECT arrow{ arrowLeft, box.top, arrowLeft + S(14), box.bottom };
			DrawChevron(dc, arrow, node && node->open ? 3 : 1,
				selected ? g.cText : Mix(g.cText, g.cBg, 30), true);
		}
		const int textLeft = box.left + RowTextLeft(item);
		RECT textRect{ textLeft, box.top, box.right - S(30), box.bottom };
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
		RECT iconBox{ box.right - S(24), box.top + (TabRowH() - S(12)) / 2,
			box.right - S(12), box.top + (TabRowH() + S(12)) / 2 };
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
		// 插入线按不等高行表算（第 172 条）：不能再用 dropSlot × 固定行高。
		int y = SidebarSlotTop(g.dropSlot);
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

