#include "ui/ui.h"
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
//  Thumbnails for visible items
// ---------------------------------------------------------------------------

void RequestVisibleThumbs()
{
	if (!IconViewMode()) return;
	int size = IconPx();
	int requested = 0;
	// 抽帧线程池有 4 条，队列保持两轮的量，既不空转也不让"已请求但还没回来"的条目挡住后续。
	int limit = 8 - ThumbPendingCount();
	if (limit <= 0) return;
	int count = (int)g.visible.size();
	RECT list = ListRect();
	int firstVisible = 0;
	if (IconViewMode())
	{
		int columns = IconColumns();
		int rows = count > 0 ? (count + columns - 1) / columns : 0;
		// 行高表有效时不需要再借 DC 量字：每秒一次 GetDC 纯属白跑。
		if (!g.iconLabelRowsValid)
		{
			// 只是量文字宽度，不碰窗口像素：拿屏幕 DC 就够，别去借窗口 DC。
			HDC dc = GetDC(nullptr);
			EnsureIconRowHeights(dc);
			ReleaseDC(nullptr, dc);
		}
		if (rows > 0 && (int)g.iconRowTops.size() > rows)
		{
			int threshold = g.scrollY + HeaderH() - S(6);
			if (threshold < 0) threshold = 0;
			auto it = std::upper_bound(g.iconRowTops.begin(), g.iconRowTops.end(), threshold);
			int row = (int)(it - g.iconRowTops.begin()) - 1;
			if (row < 0) row = 0;
			firstVisible = row * columns;
		}
	}
	else
	{
		firstVisible = std::max(0, g.scrollY / RowH());
	}
	if (firstVisible >= count) firstVisible = count > 0 ? count - 1 : 0;
	for (int vi = firstVisible; vi < count && requested < limit; ++vi)
	{
		int ei = g.visible[vi];
		const Entry& entry = g.entries[ei];
		RECT item = ItemRect(vi);
		if (item.bottom < list.top || item.top > list.bottom) continue;
		uint64_t stamp = entry.size ^ ((uint64_t)entry.mtime.dwLowDateTime << 32) ^ entry.mtime.dwHighDateTime;
		// 按时间戳校验：文件夹内容变化后，旧预览视为不存在，重新向 Shell 取。
		Thumb* have = FindThumb(entry.path, size, stamp);
		if (have)
		{
			// 手上这张是"小图顶大坑"（系统缓存里只有 96，却在 144 的位置上用）：
			// 先放大显示，同时补一次正确尺寸，每个条目每视图只补一次。
			if (!ThumbUndersized(*have, size)) continue;
			if (ThumbUpgradeTried(entry.path, size)) continue;
			MarkThumbUpgradeTried(entry.path, size);
		}
		if (ThumbPending(entry.path, size)) continue;
		if (ThumbFailed(entry.path, size)) continue;

		RequestThumb(entry.path, size, entry.size, stamp);
		++requested;
	}
}
