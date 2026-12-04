#include "ui/ui.h"
#include "ui/chrome_parts.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "filesystem/filesystem.h"

#include <algorithm>
#include <cstdio>

void DrawStatus(HDC dc)
{
	RECT rc = StatusRect();
	Fill(dc, rc, g.cChrome);
	Line(dc, rc.left, rc.top, rc.right, rc.top, g.cBorder);

	std::wstring left;
	bool error = false;
	if (!g.status.empty() && NowMs() - g.statusAt < 4000)
	{
		left = g.status;
		error = g.statusError;
	}
	else
	{
		int total = (int)g.visible.size();
		int selected = SelectedCount();
		wchar_t buffer[256] = {};
		if (selected > 0)
		{
			uint64_t bytes = SelectedBytes();
			// 选中项没有可统计的字节（例如只有文件夹）时不显示 "0 B"，但分隔符保留。
			if (bytes > 0)
				swprintf_s(buffer, L"%d 个项目 | 选中 %d 个项目 %s |", total, selected, FormatSize(bytes).c_str());
			else
				swprintf_s(buffer, L"%d 个项目 | 选中 %d 个项目 |", total, selected);
		}
		else
		{
			swprintf_s(buffer, L"%d 个项目", total);
		}
		left = buffer;
		if (g.scanning) left = L"正在读取…  |  " + left;
	}

	// 左对齐（第 165 条，用户要求）：和资源管理器一致，从左边起排，
	// 眼睛不用每换一次目录就重新找一个居中的位置。
	RECT textRect{ rc.left + S(12), rc.top, rc.right - S(12), rc.bottom };
	Text(dc, left, textRect, error ? g.cDanger : g.cText, g.fontUi,
		DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
}

