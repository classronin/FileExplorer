#include "ui/ui.h"
#include "ui/pane.h"
#include "ui/list_internal.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "app/app.h"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <unordered_map>
#include <unordered_set>

// ---------------------------------------------------------------------------
//  Metrics
// ---------------------------------------------------------------------------

std::wstring ListEntryLabel(const Entry& entry)
{
	// 搜索结果的 display 是父目录路径，不再是"子目录\文件名"；
	// 名称位永远用真名，路径另起一行画。
	std::wstring text = entry.name;
	if (!entry.isDir && ExtensionOf(entry.name) == L".lnk" && text.size() > 4 &&
		_wcsicmp(text.c_str() + text.size() - 4, L".lnk") == 0)
		text.resize(text.size() - 4);
	return text;
}

// 搜索结果第二行：条目所在的目录。display 由搜索线程填好，
// 万一为空就自己从 path 上截一段，保证这一行不会画成空白。
std::wstring SearchEntryPath(const Entry& entry)
{
	if (!entry.display.empty()) return entry.display;
	size_t pos = entry.path.find_last_of(L"\\/");
	if (pos == std::wstring::npos) return std::wstring();
	if (pos == 2 && entry.path.size() > 2 && entry.path[1] == L':') return entry.path.substr(0, 3);
	return entry.path.substr(0, pos);
}

// 剪切集合按路径哈希，只在剪贴板变化时重建，绘制时 O(1) 判断。
static std::unordered_set<std::wstring> gCutSet;
static int gCutSetVersion = -1;

static std::wstring LowerKey(const std::wstring& value)
{
	std::wstring key = value;
	for (wchar_t& ch : key) ch = (wchar_t)towlower(ch);
	return key;
}

bool ListIsCutEntry(const Entry& entry)
{
	if (!g.cut || g.clip.empty()) return false;
	if (gCutSetVersion != g.clipVersion)
	{
		gCutSet.clear();
		gCutSet.reserve(g.clip.size() * 2);
		for (const std::wstring& path : g.clip) gCutSet.insert(LowerKey(path));
		gCutSetVersion = g.clipVersion;
	}
	return gCutSet.find(LowerKey(entry.path)) != gCutSet.end();
}

int ListScrollW() { return S(9); }
int ListScrollH() { return S(9); }
bool DrivesView() { return IsDrivesPath(g.path); }
// 搜索结果的行样式：名称在上、路径在下。只影响排版，不新增视图。
bool SearchView() { return g.searchResults && !DrivesView(); }
// 驱动器行自己一套：图标 + 名称 + 容量条，行高比详细信息高一点，
// 不给它开列头，也不受"查看"菜单影响。
int HeaderH() { return g.view == ViewDetails && !DrivesView() ? S(26) : 0; }
// 驱动器平铺行：名称 / 容量条 / 可用空间 三行，比普通行高一截。
int RowH()
{
	if (DrivesView()) return S(66);
	// 搜索结果要放两行字（名称 + 路径），普通行是 24。
	if (SearchView()) return S(44);
	return S(24);
}

bool IconViewMode()
{
	return g.view == ViewExtraLarge || g.view == ViewLargeIcon || g.view == ViewMediumIcon;
}

int IconLabelLines()
{
	if (g.view == ViewExtraLarge) return 2;
	if (g.view == ViewLargeIcon || g.view == ViewMediumIcon) return 4;
	return 1;
}

int IconLabelLineHeight(HDC dc)
{
	static HFONT cachedFont = nullptr;
	static int cachedHeight = 0;
	if (cachedFont == g.fontUi && cachedHeight > 0) return cachedHeight;

	bool owns = false;
	if (!dc)
	{
		dc = g.hwnd ? GetDC(g.hwnd) : nullptr;
		if (!dc) return S(18);
		owns = true;
	}

	HGDIOBJ old = SelectObject(dc, g.fontUi);
	TEXTMETRICW metrics{};
	int height = GetTextMetricsW(dc, &metrics) ? metrics.tmHeight + S(1) : S(18);
	SelectObject(dc, old);
	if (owns) ReleaseDC(g.hwnd, dc);
	cachedFont = g.fontUi;
	cachedHeight = height;
	return height;
}

int IconPx()
{
	if (g.view == ViewExtraLarge) return S(256);
	if (g.view == ViewLargeIcon) return S(96);
	if (g.view == ViewMediumIcon) return S(48);
	return S(16);
}

int CellW()
{
	// 窗口比例对照 Windows：超大 256px、大 96px、中 48px；列表/详细信息 16px。
	if (g.view == ViewExtraLarge) return S(300);
	if (g.view == ViewLargeIcon) return S(136);
	if (g.view == ViewMediumIcon) return S(104);
	return S(24);
}

// ---------------------------------------------------------------------------
//  驱动器页：真正的平铺网格（固定宽 tile，左→右排、换行换列）
//  tile 宽度按本视图最长名称自适应，短名称不留大片空白，长名称不被提前截断。
// ---------------------------------------------------------------------------
static int gDriveTextW = -1;

int DriveTileH()
{
	return RowH();
}

int DriveTileWCalc()
{
	// 缓存"本视图最宽的一段文字"（名称和"可用 X，共 Y"取大者），
	// 窗口宽度/滚动条变化每次都重新夹取，避免拉窗口后 tile 宽度失真。
	if (gDriveTextW < 0)
	{
		gDriveTextW = 0;
		HDC dc = CreateCompatibleDC(nullptr);
		if (dc)
		{
			HGDIOBJ old = SelectObject(dc, g.fontUi);
			for (size_t i = 0; i < g.visible.size(); ++i)
			{
				int index = g.visible[i];
				if (index < 0 || index >= (int)g.entries.size()) continue;
				const Entry& entry = g.entries[index];
				std::wstring label = ListEntryLabel(entry);
				SIZE size{};
				if (GetTextExtentPoint32W(dc, label.c_str(), (int)label.size(), &size) && (int)size.cx > gDriveTextW)
					gDriveTextW = size.cx;

				// 容量那一行常比盘符名称长得多（"可用 181.01 GB，共 475.13 GB"），
				// 只按名称算宽会把这句话省成省略号。
				std::wstring info;
				if (entry.totalBytes > 0)
					info = L"可用 " + FormatSize(entry.freeBytes) + L"，共 " + FormatSize(entry.totalBytes);
				else
					info = L"可用 —";
				if (!info.empty())
				{
					GetTextExtentPoint32W(dc, info.c_str(), (int)info.size(), &size);
					if ((int)size.cx > gDriveTextW) gDriveTextW = size.cx;
				}
			}
			SelectObject(dc, old);
			DeleteDC(dc);
		}
	}

	int tile = S(12) + S(48) + S(12) + gDriveTextW + S(18);
	if (tile < S(260)) tile = S(260);
	if (tile > S(460)) tile = S(460);

	int width = ListRect().right - ListRect().left - ListScrollW() - S(12);
	if (tile > width) tile = width;
	if (tile < S(160)) tile = S(160);
	return tile;
}

void ResetDriveTileWidth()
{
	gDriveTextW = -1;
}

int DriveColumns()
{
	int width = ListRect().right - ListRect().left - ListScrollW() - S(12);
	int columns = width / DriveTileWCalc();
	if (columns < 1) columns = 1;
	return columns;
}

int DriveRows(int count)
{
	int columns = DriveColumns();
	return count > 0 ? (count + columns - 1) / columns : 0;
}

static int IconRowBaseH()
{
	return S(6) + IconPx() + S(4) + S(4);
}

static int IconRowHForLines(int lines)
{
	int height = IconRowBaseH() + lines * IconLabelLineHeight();
	// 搜索结果在名称下面多一行所在路径，行高跟着加一行，不重叠不裁切。
	if (SearchView()) height += IconLabelLineHeight();
	return height;
}

void EnsureIconRowHeights(HDC dc)
{
	if (!IconViewMode()) return;
	if (g.iconLabelRowsValid) return;

	// Windows 图标视图按行排版：该行所有条目统一取本行名称的最大换行行数。
	g.iconRowHeights.clear();
	g.iconRowTops.clear();
	int count = (int)g.visible.size();
	int columns = IconColumns();
	int rows = count > 0 ? (count + columns - 1) / columns : 0;
	int cap = IconLabelLines();
	int width = CellW() - S(8);
	g.iconRowHeights.reserve(rows);

	if (!dc)
	{
		for (int row = 0; row < rows; ++row) g.iconRowHeights.push_back(IconRowHForLines(1));
	}
	else
	{
		HGDIOBJ oldFont = SelectObject(dc, g.fontUi);
		for (int row = 0; row < rows; ++row)
		{
			int maxRows = 1;
			int first = row * columns;
			int last = std::min(first + columns, count);
			for (int vi = first; vi < last; ++vi)
			{
				const Entry& entry = g.entries[g.visible[vi]];
				std::vector<IconLabelLine> lines = IconLabelLayout(dc, ListEntryLabel(entry), width, cap, false);
				if ((int)lines.size() > maxRows) maxRows = (int)lines.size();
				if (maxRows >= cap) break;
			}
			g.iconRowHeights.push_back(IconRowHForLines(maxRows));
		}
		if (oldFont) SelectObject(dc, oldFont);
	}

	// 行顶坐标前缀和：ItemRect/ContentH/命中测试从 O(行数) 降为 O(1)。
	g.iconRowTops.resize((size_t)rows + 1);
	int top = 0;
	for (int row = 0; row < rows; ++row)
	{
		g.iconRowTops[row] = top;
		top += g.iconRowHeights[row];
	}
	g.iconRowTops[rows] = top;
	g.iconLabelRowsValid = true;
}

int IconRowH(int row)
{
	if (!IconViewMode()) return S(24);
	if (!g.iconLabelRowsValid || row < 0 || row >= (int)g.iconRowHeights.size())
	{
		HDC dc = g.hwnd ? GetDC(g.hwnd) : GetDC(nullptr);
		EnsureIconRowHeights(dc);
		if (g.hwnd) ReleaseDC(g.hwnd, dc);
		else ReleaseDC(nullptr, dc);
	}
	if (row < 0 || row >= (int)g.iconRowHeights.size()) return IconRowHForLines(1);
	return g.iconRowHeights[row];
}

int IconRowTop(int row)
{
	if (!g.iconLabelRowsValid || row < 0 || row >= (int)g.iconRowHeights.size())
	{
		HDC dc = g.hwnd ? GetDC(g.hwnd) : GetDC(nullptr);
		EnsureIconRowHeights(dc);
		if (g.hwnd) ReleaseDC(g.hwnd, dc);
		else ReleaseDC(nullptr, dc);
	}
	if (row >= 0 && row < (int)g.iconRowTops.size())
		return ListRect().top + S(6) + g.iconRowTops[row];
	return ListRect().top + S(6);
}

int CellH()
{
	if (!IconViewMode()) return S(24);
	HDC dc = g.hwnd ? GetDC(g.hwnd) : GetDC(nullptr);
	EnsureIconRowHeights(dc);
	if (g.hwnd) ReleaseDC(g.hwnd, dc);
	else ReleaseDC(nullptr, dc);
	return g.iconRowHeights.empty() ? IconRowHForLines(1) : g.iconRowHeights[0];
}

bool DetailsColumnVisible(int column)
{
	if (column == DetailsName) return true;
	if (column == DetailsSize) return g.detailsShowSize;
	if (column == DetailsDate) return g.detailsShowDate;
	if (column == DetailsResolution) return g.detailsShowRes;
	if (column == DetailsDuration) return g.detailsShowDuration;
	return false;
}

int DetailsColumnWidth(int column)
{
	if (column == DetailsName) return g.detailsNameW;
	if (column == DetailsSize) return g.detailsSizeW;
	if (column == DetailsDate) return g.detailsDateW;
	if (column == DetailsResolution) return g.detailsResW;
	if (column == DetailsDuration) return g.detailsDurationW;
	return 0;
}

DetailsLayout GetDetailsLayout()
{
	DetailsLayout layout;
	RECT list = ListRect();
	int limit = list.right - ListScrollW() - S(12);

	// 左对齐排布：名称列占固定宽度，其余列按 detailsOrder 依次向右接。
	// 这样取消勾选某一列时，其余已勾选列的起点不动（资源管理器行为）；
	// 以前是从右边缘往回排，删一列会让所有列整体右移。
	int left = list.left + S(6);
	layout.left[DetailsName] = left + S(24);
	int nameWidth = S(g.detailsNameW);
	if (nameWidth < S(120)) nameWidth = S(120);
	layout.right[DetailsName] = layout.left[DetailsName] + nameWidth;
	left = layout.right[DetailsName];

	for (int i = 0; i < 4; ++i)
	{
		int column = g.detailsOrder[i];
		if (!DetailsColumnVisible(column)) continue;
		int width = S(DetailsColumnWidth(column));
		if (width < S(50)) width = S(50);
		if (width > S(600)) width = S(600);
		layout.visible[column] = true;
		layout.left[column] = left;
		layout.right[column] = left + width;
		left += width;
	}
	(void)limit;
	return layout;
}

int DetailsDividerAt(POINT pt)
{
	if (g.view != ViewDetails) return -1;
	RECT list = ListRect();
	if (pt.x < list.left || pt.x >= list.right) return -1;
	if (pt.y < list.top || pt.y >= list.top + HeaderH()) return -1;

	DetailsLayout layout = GetDetailsLayout();
	// 分隔条归属它左边那一列：拖动改的是左边列的宽度。
	int owner = DetailsName;
	if (pt.x >= layout.left[DetailsName] - S(3) && pt.x <= layout.left[DetailsName] + S(3))
		return DetailsName;
	for (int i = 0; i < 4; ++i)
	{
		int column = g.detailsOrder[i];
		if (!layout.visible[column]) continue;
		int x = layout.left[column];
		if (pt.x >= x - S(3) && pt.x <= x + S(3)) return owner;
		owner = column;
	}
	return -1;
}

int DetailsColumnAt(POINT pt)
{
	if (g.view != ViewDetails) return -1;
	RECT list = ListRect();
	if (pt.x < list.left || pt.x >= list.right) return -1;
	if (pt.y < list.top || pt.y >= list.top + HeaderH()) return -1;

	DetailsLayout layout = GetDetailsLayout();
	// 表头整行可点：左边距归名称列，最后一列右侧的空白归最后一列。
	// 否则点在表头空白处（列区之外）返回 -1，整次点击就什么都不做。
	if (pt.x < layout.left[DetailsName]) return DetailsName;
	int last = DetailsName;
	for (int i = 0; i < 4; ++i)
	{
		int column = g.detailsOrder[i];
		if (layout.visible[column]) last = column;
	}
	for (int column = DetailsName; column < DetailsColumnCount; ++column)
	{
		if (!layout.visible[column]) continue;
		if (pt.x >= layout.left[column] && pt.x < layout.right[column]) return column;
	}
	return last;
}

static void SetDetailsColumnWidth(int column, int width)
{
	if (column == DetailsName) g.detailsNameW = width;
	else if (column == DetailsSize) g.detailsSizeW = width;
	else if (column == DetailsDate) g.detailsDateW = width;
	else if (column == DetailsResolution) g.detailsResW = width;
	else if (column == DetailsDuration) g.detailsDurationW = width;
}

void BeginDetailsResize(int column, POINT pt)
{
	g.detailsResizeColumn = column;
	g.detailsResizeStartX = pt.x;
	g.detailsResizeStartW = DetailsColumnWidth(column);
}

void DragDetailsResize(POINT pt)
{
	if (g.detailsResizeColumn < 0 || g.detailsResizeColumn >= DetailsColumnCount) return;
	// 左对齐布局：往右拖就是加宽左边这一列。
	// 起点宽度是"96dpi 基准值"，拖动量是像素，先换算到像素再回写基准值，
	// 否则 125%/150% 缩放下拖动距离和列宽不一致。
	int widthPx = S(g.detailsResizeStartW) + (pt.x - g.detailsResizeStartX);
	int minPx = S(g.detailsResizeColumn == DetailsName ? 120 : 50);
	int maxPx = S(900);
	if (widthPx < minPx) widthPx = minPx;
	if (widthPx > maxPx) widthPx = maxPx;
	SetDetailsColumnWidth(g.detailsResizeColumn, MulDiv(widthPx, 96, g.dpi > 0 ? g.dpi : 96));
	g.listLayoutValid = false;
	if (g.hwnd) InvalidateAll();
}

void EndDetailsResize()
{
	if (g.detailsResizeColumn < 0) return;
	g.detailsResizeColumn = -1;
	SaveConfig();
	if (g.hwnd) InvalidateAll();
}

void ApplyDetailsSort(int column)
{
	if (column < DetailsName || column >= DetailsColumnCount) return;
	if (g.sortColumn == column) g.sortAscending = !g.sortAscending;
	else
	{
		g.sortColumn = column;
		// 修改日期第一次点按倒序（资源管理器习惯），其余先升序。
		g.sortAscending = column != DetailsDate;
	}
	RebuildVisible();
	ClampScroll();
	SaveConfig();
	if (g.hwnd) InvalidateAll();
}

// 表头按下就排序，不依赖 WM_LBUTTONUP：按下 → 抬起之间丢消息也不会整条链路失效。
// 真开始拖动换列时用 RestoreSortBeforeDrag() 把这笔排序撤掉。
void BeginHeaderSort(int column, POINT pt)
{
	g.detailsPressColumn = column;
	g.detailsPressPoint = pt;
	g.sortBeforeColumn = g.sortColumn;
	g.sortBeforeAscending = g.sortAscending;
	ApplyDetailsSort(column);
}

static void RestoreSortBeforeDrag()
{
	if (g.sortColumn == g.sortBeforeColumn && g.sortAscending == g.sortBeforeAscending) return;
	g.sortColumn = g.sortBeforeColumn;
	g.sortAscending = g.sortBeforeAscending;
	RebuildVisible();
	ClampScroll();
}

static int DetailsDropSlot(POINT pt)
{
	DetailsLayout layout = GetDetailsLayout();
	int slot = 0;
	for (int i = 0; i < 4; ++i)
	{
		int column = g.detailsOrder[i];
		if (!layout.visible[column]) continue;
		int middle = (layout.left[column] + layout.right[column]) / 2;
		if (pt.x > middle) slot = i + 1;
		else break;
	}
	return slot;
}

void BeginDetailsColumnDrag(int column, POINT pt)
{
	if (column <= DetailsName || column >= DetailsColumnCount) return;
	g.detailsDragColumn = column;
	g.detailsDragStartX = pt.x;
	g.detailsDropSlot = -1;
	g.detailsReordering = false;
}

void DragDetailsColumn(POINT pt)
{
	if (g.detailsDragColumn <= DetailsName) return;
	if (!g.detailsReordering)
	{
		int dx = pt.x - g.detailsDragStartX;
		if (dx > S(4) || dx < -S(4)) g.detailsReordering = true;
	}
	if (g.detailsReordering)
	{
		g.detailsDropSlot = DetailsDropSlot(pt);
		if (g.hwnd) InvalidateAll();
	}
}

void EndDetailsColumnDrag()
{
	bool changed = false;
	if (g.detailsReordering && g.detailsDropSlot >= 0)
	{
		int from = -1;
		for (int i = 0; i < 4; ++i)
		{
			if (g.detailsOrder[i] == g.detailsDragColumn) { from = i; break; }
		}
		if (from >= 0)
		{
			int to = g.detailsDropSlot;
			if (to > from) --to;
			if (to < 0) to = 0;
			if (to > 3) to = 3;
			if (to != from)
			{
				int column = g.detailsOrder[from];
				if (from < to)
				{
					for (int i = from; i < to; ++i) g.detailsOrder[i] = g.detailsOrder[i + 1];
				}
				else
				{
					for (int i = from; i > to; --i) g.detailsOrder[i] = g.detailsOrder[i - 1];
				}
				g.detailsOrder[to] = column;
				changed = true;
			}
		}
	}
	g.detailsDragColumn = -1;
	g.detailsDropSlot = -1;
	g.detailsReordering = false;
	if (changed)
	{
		// 真换了列：这次按下被当成拖动，按下时做的那笔排序撤掉。
		RestoreSortBeforeDrag();
		SaveConfig();
	}
	if (g.hwnd) InvalidateAll();
}

static int LabelTextWidth(HDC dc, const std::wstring& text, int start, int count)
{
	if (count <= 0) return 0;
	SIZE size{};
	GetTextExtentPoint32W(dc, text.c_str() + start, count, &size);
	return size.cx;
}

// 图标名的换行点只认空格和制表符。
// 以前把 '-'、'_'、'/' 也算进来：文件名里 "-" "_" 极常见（2024-12-01、my_file），
// 于是这些名字动不动就被切成两行，看着跟突然换行一样（第 156 条）。
// '/' 在 Windows 文件名里本来就不合法，留在表里只会误伤。
static bool LabelBreakAfter(wchar_t ch)
{
	return ch == L' ' || ch == L'\t';
}

static int LabelTextFit(HDC dc, const std::wstring& text, int start, int count, int maxWidth, int& width)
{
	width = 0;
	if (count <= 0 || maxWidth < 1) return 0;
	int fit = 0;
	SIZE size{};
	if (!GetTextExtentExPointW(dc, text.c_str() + start, count, maxWidth, &fit, nullptr, &size))
		return 0;
	width = size.cx;
	return fit;
}

std::vector<IconLabelLine> IconLabelLayout(HDC dc, const std::wstring& text, int maxWidth,
	int maxLines, bool ellipsis)
{
	std::vector<IconLabelLine> lines;
	if (text.empty() || maxWidth < 1) return lines;

	HGDIOBJ oldFont = SelectObject(dc, g.fontUi);
	int ellipsisWidth = LabelTextWidth(dc, L"...", 0, 3);
	int length = (int)text.size();
	int start = 0;
	bool overflow = false;

	while (start < length)
	{
		if (maxLines > 0 && (int)lines.size() >= maxLines)
		{
			overflow = true;
			break;
		}

		int fitWidth = 0;
		int fit = LabelTextFit(dc, text, start, length - start, maxWidth, fitWidth);
		if (fit <= 0) fit = 1;
		int end = start + fit;
		// 剩下的整段都放得下时不要再回头找断点：以前无条件取最后一个断点，
		// 一个一屏能放下的名字只要含断点字符也会被硬切成两行（第 156 条）。
		if (end < length)
		{
			int lastBreak = -1;
			for (int i = start + 1; i < end; ++i)
			{
				if (LabelBreakAfter(text[i - 1])) lastBreak = i;
			}
			if (lastBreak > start) end = lastBreak;
		}

		IconLabelLine line;
		line.start = start;
		line.end = end;
		lines.push_back(line);
		start = end;
	}

	if (overflow && !lines.empty() && ellipsis)
	{
		IconLabelLine& line = lines.back();
		int fitWidth = 0;
		int fit = LabelTextFit(dc, text, line.start, length - line.start,
			maxWidth - ellipsisWidth, fitWidth);
		line.end = line.start + (fit > 0 ? fit : 0);
		line.ellipsis = true;
	}

	SelectObject(dc, oldFont);
	return lines;
}

int IconColumns()
{
	RECT list = ListRect();
	int width = list.right - list.left - ListScrollW() - S(12);
	int columns = width / CellW();
	if (columns < 1) columns = 1;
	return columns;
}

static void BuildListColumns(HDC dc, int rows)
{
	g.listColumnWidths.clear();
	g.listColumnLefts.clear();
	g.listContentW = 0;

	int count = (int)g.visible.size();
	if (count <= 0 || rows <= 0) return;

	int columns = (count + rows - 1) / rows;
	g.listColumnWidths.assign(columns, S(38));

	HGDIOBJ oldFont = nullptr;
	if (dc) oldFont = SelectObject(dc, g.fontUi);
	for (int vi = 0; vi < count; ++vi)
	{
		int column = vi / rows;
		if (column < 0 || column >= columns) continue;
		const std::wstring& name = ListEntryLabel(g.entries[g.visible[vi]]);
		SIZE size{};
		if (dc) GetTextExtentPoint32W(dc, name.c_str(), (int)name.size(), &size);
		int width = size.cx + S(38);
		if (width > g.listColumnWidths[column]) g.listColumnWidths[column] = width;
	}
	if (dc) SelectObject(dc, oldFont);

	g.listColumnLefts.resize(columns + 1, 0);
	for (int col = 0; col < columns; ++col)
		g.listColumnLefts[col + 1] = g.listColumnLefts[col] + g.listColumnWidths[col];
	g.listContentW = g.listColumnLefts[columns];
}

void EnsureListLayout()
{
	if (g.listLayoutValid) return;
	g.listLayoutValid = true;
	g.listColumnWidths.clear();
	g.listColumnLefts.clear();
	g.listRows = 1;
	g.listContentW = 0;
	g.listHasHScroll = false;
	if (g.view != ViewList) return;

	RECT list = ListRect();
	int height = list.bottom - list.top;
	int viewport = list.right - list.left;
	int rows = std::max(1, height / RowH());

	HDC dc = GetDC(g.hwnd);
	BuildListColumns(dc, rows);
	if (g.listContentW > viewport)
	{
		g.listHasHScroll = true;
		int compactRows = std::max(1, (height - ListScrollH()) / RowH());
		if (compactRows != rows)
		{
			rows = compactRows;
			BuildListColumns(dc, rows);
		}
	}
	if (dc) ReleaseDC(g.hwnd, dc);

	g.listRows = rows;
}

int ListColumnWidth(int column)
{
	EnsureListLayout();
	if (column < 0 || column >= (int)g.listColumnWidths.size()) return 0;
	return g.listColumnWidths[column];
}

int ListColumnLeft(int column)
{
	EnsureListLayout();
	if (column < 0) return 0;
	if (column >= (int)g.listColumnLefts.size()) return g.listContentW;
	return g.listColumnLefts[column];
}

int ListRows()
{
	EnsureListLayout();
	return g.listRows;
}

int ListColumns()
{
	EnsureListLayout();
	return (int)g.listColumnWidths.size();
}

int ListContentW()
{
	EnsureListLayout();
	return g.listContentW;
}

int ListViewportW()
{
	RECT list = ListRect();
	return list.right - list.left;
}

bool HScrollVisible()
{
	// 驱动器页永远走自己的平铺网格，不参与列表视图的横向滚动。
	if (DrivesView()) return false;
	if (g.view != ViewList) return false;
	EnsureListLayout();
	return g.listHasHScroll;
}

int ViewportH()
{
	RECT list = ListRect();
	return list.bottom - list.top - HeaderH();
}

int ContentH()
{
	int count = (int)g.visible.size();
	if (IconViewMode())
	{
		int columns = IconColumns();
		int rows = count > 0 ? (count + columns - 1) / columns : 0;
		if (!g.iconLabelRowsValid || (int)g.iconRowTops.size() <= rows)
		{
			HDC dc = g.hwnd ? GetDC(g.hwnd) : GetDC(nullptr);
			EnsureIconRowHeights(dc);
			if (g.hwnd) ReleaseDC(g.hwnd, dc);
			else ReleaseDC(nullptr, dc);
		}
		int content = S(6) + S(8);
		if (rows > 0 && rows < (int)g.iconRowTops.size()) content += g.iconRowTops[rows];
		return content;
	}
	if (DrivesView()) return DriveRows(count) * DriveTileH() + S(6);
	if (g.view == ViewList) return ListRows() * RowH();
	return count * RowH();
}

int TotalVisible()
{
	return (int)g.visible.size();
}

RECT ScrollTrack()
{
	RECT list = ListRect();
	return RECT{ list.right - S(10), list.top + HeaderH(), list.right - S(2), list.bottom - S(2) };
}

bool ScrollVisible()
{
	if (g.view == ViewList) return false;
	return ContentH() > ViewportH();
}

RECT ScrollThumb()
{
	RECT track = ScrollTrack();
	int trackHeight = track.bottom - track.top;
	int content = ContentH();
	int view = ViewportH();
	if (trackHeight <= 0 || content <= 0) return RECT{ track.left, track.top, track.right, track.top };
	int thumbHeight = std::max(S(24), view * trackHeight / content);
	if (thumbHeight > trackHeight) thumbHeight = trackHeight;
	int maxScroll = content - view;
	int offset = maxScroll <= 0 ? 0 : (g.scrollY * (trackHeight - thumbHeight) / maxScroll);
	return RECT{ track.left, track.top + offset, track.right, track.top + offset + thumbHeight };
}

// ---------------------------------------------------------------------------
//  Geometry
// ---------------------------------------------------------------------------

RECT ItemRect(int visibleIndex)
{
	RECT list = ListRect();
	if (DrivesView())
	{
		// 驱动器页有自己的排版，"查看"视图对它无效：
		// 必须排在 ViewList 分支之前，否则回驱动器视时会渲染成列表。
		int columns = DriveColumns();
		int column = visibleIndex % columns;
		int row = visibleIndex / columns;
		int tileW = DriveTileWCalc();
		int tileH = DriveTileH();
		int left = list.left + S(6) + column * tileW;
		int top = list.top + S(4) + row * tileH - g.scrollY;
		return RECT{ left, top, left + tileW, top + tileH };
	}
	if (IconViewMode())
	{
		int columns = IconColumns();
		int column = visibleIndex % columns;
		int row = visibleIndex / columns;
		int left = list.left + S(6) + column * CellW();
		int top = IconRowTop(row) - g.scrollY;
		return RECT{ left, top, left + CellW(), top + IconRowH(row) };
	}

	if (g.view == ViewList)
	{
		int rows = ListRows();
		int column = visibleIndex / rows;
		int row = visibleIndex % rows;
		int left = list.left + ListColumnLeft(column) - g.scrollX;
		int top = list.top + row * RowH();
		return RECT{ left, top, left + ListColumnWidth(column), top + RowH() };
	}

	int top = list.top + HeaderH() + visibleIndex * RowH() - g.scrollY;
	return RECT{ list.left, top, list.right - ListScrollW() - S(2), top + RowH() };
}

RECT NameRect(int visibleIndex)
{
	RECT item = ItemRect(visibleIndex);
	if (IconViewMode())
	{
		int top = item.top + S(6) + IconPx() + S(4);
		return RECT{ item.left + S(4), top, item.right - S(4), item.bottom - S(2) };
	}
	if (g.view == ViewDetails)
	{
		DetailsLayout layout = GetDetailsLayout();
		return RECT{ item.left + S(30), item.top, layout.right[DetailsName] - S(8), item.bottom };
	}
	return RECT{ item.left + S(30), item.top, item.right - S(8), item.bottom };
}

int ItemAt(POINT pt)
{
	RECT list = ListRect();
	if (g.view == ViewList && !DrivesView())
	{
		if (pt.x < list.left || pt.x >= list.right) return -1;
		int bottom = list.bottom - (HScrollVisible() ? ListScrollH() : 0);
		if (pt.y < list.top || pt.y >= bottom) return -1;
		int x = pt.x - list.left + g.scrollX;
		int y = pt.y - list.top;
		int columns = ListColumns();
		int column = 0;
		while (column < columns && x >= ListColumnLeft(column + 1)) ++column;
		if (column >= columns) return -1;
		int row = y / RowH();
		int index = column * ListRows() + row;
		if (index < 0 || index >= (int)g.visible.size()) return -1;
		return index;
	}

	if (pt.x < list.left || pt.x >= list.right - ListScrollW() - S(2)) return -1;
	if (pt.y < list.top + HeaderH() || pt.y >= list.bottom) return -1;

	if (DrivesView())
	{
		int columns = DriveColumns();
		int x = pt.x - list.left - S(6);
		int y = pt.y - list.top - S(4) + g.scrollY;
		if (x < 0 || y < 0) return -1;
		int column = x / DriveTileWCalc();
		int row = y / DriveTileH();
		if (column < 0 || column >= columns) return -1;
		int index = row * columns + column;
		if (index < 0 || index >= (int)g.visible.size()) return -1;
		return index;
	}

	if (IconViewMode())
	{
		int columns = IconColumns();
		int x = pt.x - list.left - S(6);
		int y = pt.y - list.top - S(6) + g.scrollY;
		if (x < 0 || y < 0) return -1;
		int rows = ((int)g.visible.size() + columns - 1) / columns;
		if (!g.iconLabelRowsValid || (int)g.iconRowTops.size() <= rows)
		{
			HDC dc = g.hwnd ? GetDC(g.hwnd) : GetDC(nullptr);
			EnsureIconRowHeights(dc);
			if (g.hwnd) ReleaseDC(g.hwnd, dc);
			else ReleaseDC(nullptr, dc);
		}
		int row = 0;
		if (rows > 0 && (int)g.iconRowTops.size() > rows)
		{
			auto it = std::upper_bound(g.iconRowTops.begin(), g.iconRowTops.end(), y);
			row = (int)(it - g.iconRowTops.begin()) - 1;
			if (row < 0) row = 0;
		}
		if (row >= rows) return -1;
		int column = x / CellW();
		if (column < 0 || column >= columns) return -1;
		int index = row * columns + column;
		if (index < 0 || index >= (int)g.visible.size()) return -1;
		return index;
	}

	int index = (pt.y - list.top - HeaderH() + g.scrollY) / RowH();
	if (index < 0 || index >= (int)g.visible.size()) return -1;
	return index;
}

// ---------------------------------------------------------------------------
//  Scrolling
// ---------------------------------------------------------------------------

void ClampScroll()
{
	if (g.view == ViewList && !DrivesView())
	{
		int maxScroll = ListContentW() - ListViewportW();
		if (maxScroll < 0) maxScroll = 0;
		if (g.scrollX > maxScroll) g.scrollX = maxScroll;
		if (g.scrollX < 0) g.scrollX = 0;
		return;
	}

	int maxScroll = ContentH() - ViewportH();
	if (maxScroll < 0) maxScroll = 0;
	if (g.scrollY > maxScroll) g.scrollY = maxScroll;
	if (g.scrollY < 0) g.scrollY = 0;
}

void EnsureVisible(int visibleIndex)
{
	if (visibleIndex < 0) return;
	RECT list = ListRect();
	RECT item = ItemRect(visibleIndex);
	if (g.view == ViewList && !DrivesView())
	{
		if (item.left < list.left) g.scrollX += item.left - list.left;
		else if (item.right > list.right) g.scrollX += item.right - list.right;
		ClampScroll();
		RequestVisibleThumbs();
		return;
	}

	int top = list.top + HeaderH();
	if (item.top < top)
	{
		g.scrollY -= (top - item.top);
		ClampScroll();
		RequestVisibleThumbs();
	}
	else if (item.bottom > list.bottom)
	{
		g.scrollY += (item.bottom - list.bottom);
		ClampScroll();
		RequestVisibleThumbs();
	}
}

void ScrollList(int delta)
{
	if (g.view == ViewList)
	{
		ScrollListX(delta);
		return;
	}
	g.scrollY += delta;
	ClampScroll();
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
}

void ScrollListX(int delta)
{
	g.scrollX += delta;
	ClampScroll();
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
}

bool OverScrollbar(POINT pt)
{
	if (!ScrollVisible()) return false;
	RECT track = ScrollTrack();
	return pt.x >= track.left - S(2) && pt.x < track.right + S(2) && pt.y >= track.top && pt.y < track.bottom;
}

void BeginScrollbarDrag(POINT pt)
{
	if (!ScrollVisible()) return;
	RECT thumb = ScrollThumb();
	g.scrollbarGrab = 1;
	if (pt.y >= thumb.top && pt.y < thumb.bottom)
	{
		g.scrollbarOffset = pt.y - thumb.top;
	}
	else
	{
		g.scrollbarOffset = (thumb.bottom - thumb.top) / 2;
	}
	DragScrollbar(pt);
}

void DragScrollbar(POINT pt)
{
	if (!g.scrollbarGrab) return;
	RECT track = ScrollTrack();
	RECT thumb = ScrollThumb();
	int thumbHeight = thumb.bottom - thumb.top;
	int span = (track.bottom - track.top) - thumbHeight;
	if (span <= 0) return;
	int position = pt.y - g.scrollbarOffset - track.top;
	if (position < 0) position = 0;
	if (position > span) position = span;
	int maxScroll = ContentH() - ViewportH();
	if (maxScroll < 0) maxScroll = 0;
	g.scrollY = position * maxScroll / span;
	ClampScroll();
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
}

void EndScrollbarDrag()
{
	g.scrollbarGrab = 0;
}

RECT HScrollTrack()
{
	RECT list = ListRect();
	return RECT{ list.left, list.bottom - S(10), list.right - S(2), list.bottom - S(2) };
}

RECT HScrollThumb()
{
	RECT track = HScrollTrack();
	int trackWidth = track.right - track.left;
	int content = ListContentW();
	int view = ListViewportW();
	if (trackWidth <= 0 || content <= 0) return RECT{ track.left, track.top, track.left, track.bottom };
	int thumbWidth = std::max(S(24), view * trackWidth / content);
	if (thumbWidth > trackWidth) thumbWidth = trackWidth;
	int maxScroll = content - view;
	int offset = maxScroll <= 0 ? 0 : (g.scrollX * (trackWidth - thumbWidth) / maxScroll);
	return RECT{ track.left + offset, track.top, track.left + offset + thumbWidth, track.bottom };
}

bool OverHScrollbar(POINT pt)
{
	if (!HScrollVisible()) return false;
	RECT track = HScrollTrack();
	return pt.x >= track.left && pt.x < track.right && pt.y >= track.top - S(2) && pt.y < track.bottom + S(2);
}

void BeginHScrollbarDrag(POINT pt)
{
	if (!HScrollVisible()) return;
	RECT thumb = HScrollThumb();
	g.hScrollbarGrab = 1;
	if (pt.x >= thumb.left && pt.x < thumb.right)
		g.hScrollbarOffset = pt.x - thumb.left;
	else
		g.hScrollbarOffset = (thumb.right - thumb.left) / 2;
	DragHScrollbar(pt);
}

void DragHScrollbar(POINT pt)
{
	if (!g.hScrollbarGrab) return;
	RECT track = HScrollTrack();
	RECT thumb = HScrollThumb();
	int thumbWidth = thumb.right - thumb.left;
	int span = (track.right - track.left) - thumbWidth;
	if (span <= 0) return;
	int position = pt.x - g.hScrollbarOffset - track.left;
	if (position < 0) position = 0;
	if (position > span) position = span;
	int maxScroll = ListContentW() - ListViewportW();
	if (maxScroll < 0) maxScroll = 0;
	g.scrollX = position * maxScroll / span;
	ClampScroll();
	RequestVisibleThumbs();
	if (g.hwnd) InvalidateAll();
}

void EndHScrollbarDrag()
{
	g.hScrollbarGrab = 0;
}

