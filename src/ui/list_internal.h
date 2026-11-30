#pragma once
#include "core/model.h"

// file_list 拆成三个实现文件后共享的内部符号。
// 对外接口仍在 ui/ui.h，这里只放原先的 static 辅助函数。

struct DetailsLayout
{
	bool visible[DetailsColumnCount] = { true, false, false, false, false };
	int left[DetailsColumnCount] = {};
	int right[DetailsColumnCount] = {};
};

std::wstring ListEntryLabel(const Entry& entry);
std::wstring SearchEntryPath(const Entry& entry);
bool SearchView();
bool ListIsCutEntry(const Entry& entry);

DetailsLayout GetDetailsLayout();
bool DetailsColumnVisible(int column);
int DetailsColumnWidth(int column);

void EnsureIconRowHeights(HDC dc);
int IconRowH(int row);
int IconRowTop(int row);

bool ScrollVisible();
RECT ScrollTrack();
RECT ScrollThumb();
bool HScrollVisible();
RECT HScrollTrack();
RECT HScrollThumb();

void DrawIconLabel(HDC dc, const std::wstring& text, const RECT& name);

inline bool PointInRect(const RECT& rect, POINT pt)
{
	return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}
