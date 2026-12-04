#include "ui/popup_state.h"
#include "ui/ui.h"
#include "ui/inline_internal.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "app/app.h"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <string>
#include <unordered_set>

// ---------------------------------------------------------------------------
//  命名与宽度计算（输入/绘制在 inline_editor.cpp）
// ---------------------------------------------------------------------------

std::wstring NextNewFolderName()
{
	const std::wstring base = L"新建文件夹";
	if (g.path.empty()) return base;

	// 一次枚举目录建名称集合，不在循环里反复调 PathExists（最坏十万次系统调用）。
	std::unordered_set<std::wstring> existing;
	WIN32_FIND_DATAW data{};
	std::wstring pattern = ApiPath(JoinPath(g.path, L"*"));
	HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
		FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (find == INVALID_HANDLE_VALUE)
	{
		if (!PathExists(JoinPath(g.path, base))) return base;
	}
	else
	{
		do
		{
			std::wstring name = data.cFileName;
			for (wchar_t& ch : name) ch = (wchar_t)towlower(ch);
			existing.insert(name);
		} while (FindNextFileW(find, &data));
		FindClose(find);
	}

	auto taken = [&existing](const std::wstring& name)
	{
		std::wstring key = name;
		for (wchar_t& ch : key) ch = (wchar_t)towlower(ch);
		return existing.find(key) != existing.end();
	};

	if (!taken(base)) return base;
	for (int index = 1; index < 100000; ++index)
	{
		std::wstring name = base + L"-" + std::to_wstring(index);
		if (!taken(name)) return name;
	}
	return base;
}

// 测宽用的常驻内存 DC，避免每次按键都 GetDC/ReleaseDC。
static HDC MeasureDc()
{
	static HDC dc = CreateCompatibleDC(nullptr);
	return dc;
}

void FitInlineWidth()
{
	if (g.focus != FocusInline || !g.hwnd) return;
	if (g.inlineTabRemark) return;
	HDC dc = MeasureDc();
	if (!dc) return;

	RECT list = ListRect();
	int minWidth = S(80);
	int maxLeft = list.left + S(6);
	int maxRight = list.right - ListScrollW() - S(8);
	if (maxRight <= maxLeft) return;

	if (IconViewMode())
	{
		// 图标视图：编辑框保持标签宽度，长文件名靠换行自适应，不再横向撑长。
		int width = g.inlineRect.right - g.inlineRect.left;
		if (width < minWidth) width = minWidth;
		if (width > maxRight - maxLeft) width = maxRight - maxLeft;
		int left = g.inlineAnchorX - width / 2;
		if (left < maxLeft) left = maxLeft;
		if (left + width > maxRight) left = maxRight - width;
		g.inlineRect.left = left;
		g.inlineRect.right = left + width;
		return;
	}

	int textWidth = TextCaretX(dc, g.inlineText, (int)g.inlineText.size(), g.fontUi);
	int width = (std::max)(minWidth, textWidth + S(16));
	if (width > maxRight - maxLeft) width = maxRight - maxLeft;

	int left = g.inlineRect.left;
	int right = left + width;
	if (right > maxRight) right = maxRight;
	if (right <= left) right = left + S(1);
	g.inlineRect.right = right;
}

void FitInlineHeight()
{
	if (g.focus != FocusInline || !g.inlineOpen || !g.hwnd || !IconViewMode()) return;
	if (g.inlineTabRemark) return;
	HDC dc = MeasureDc();
	if (!dc) return;
	int width = g.inlineRect.right - g.inlineRect.left - S(12);
	if (width <= 0) return;
	std::vector<IconLabelLine> lines = IconLabelLayout(dc, g.inlineText, width, 0, false);
	int count = (int)lines.size();
	if (count < 1) count = 1;
	int lineHeight = IconLabelLineHeight(dc);
	int height = count * lineHeight + S(4);
	RECT list = ListRect();
	int bottom = g.inlineRect.top + height;
	int limit = list.bottom - S(2);
	if (bottom > limit) bottom = limit;
	if (bottom < g.inlineRect.top + lineHeight) bottom = g.inlineRect.top + lineHeight;
	g.inlineRect.bottom = bottom;
}
