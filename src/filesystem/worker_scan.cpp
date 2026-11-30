#include "filesystem/filesystem.h"
#include "ui/pane.h"
#include "filesystem/worker_internal.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "ui/ui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>
static bool SameScanEntry(const Entry& left, const Entry& right)
{
	return left.name == right.name &&
		left.display == right.display &&
		left.isDir == right.isDir &&
		left.link == right.link &&
		left.size == right.size &&
		left.totalBytes == right.totalBytes &&
		left.freeBytes == right.freeBytes &&
		CompareFileTime(&left.mtime, &right.mtime) == 0;
}

struct ScanPathLess
{
	bool operator()(const std::wstring& left, const std::wstring& right) const
	{
		int cmp = _wcsicmp(left.c_str(), right.c_str());
		if (cmp != 0) return cmp < 0;
		return left < right;
	}
};

// 按路径把新扫描结果合并进旧条目：旧条目保留图标/缩略图/图片尺寸，
// 只有字段或结构变化才标记需要重绘，避免 F5 清空整页重建。
static void MergeScanEntries(const std::vector<Entry>& oldEntries, const std::vector<Entry>& scanned,
	std::vector<Entry>& merged, bool& structuralChange, bool& visualChange)
{
	std::map<std::wstring, const Entry*, ScanPathLess> oldByPath;
	for (const Entry& old : oldEntries) oldByPath[old.path] = &old;

	std::vector<Entry> newEntries;
	std::vector<size_t> newIndices;
	merged.reserve(scanned.size());
	newEntries.reserve(scanned.size());

	for (const Entry& current : scanned)
	{
		auto found = oldByPath.find(current.path);
		if (found == oldByPath.end())
		{
			newIndices.push_back(merged.size());
			newEntries.push_back(current);
			merged.push_back(current);
			structuralChange = true;
			visualChange = true;
			continue;
		}

		const Entry& old = *found->second;
		Entry entry = old;
		bool contentChanged = old.isDir != current.isDir ||
			old.size != current.size ||
			CompareFileTime(&old.mtime, &current.mtime) != 0;
		if (!SameScanEntry(old, current))
		{
			visualChange = true;
			entry.name = current.name;
			entry.display = current.display;
			entry.isDir = current.isDir;
			entry.size = current.size;
			entry.mtime = current.mtime;
			// 目录可能中途被换成 junction（或被换成真目录），图标要跟着换。
			entry.link = current.link;
			if (old.link != current.link)
			{
				// 只在这一条上重取图标：ResolveEntryIcons 对普通条目全是查表，只有链接才真调 shell。
				std::vector<Entry> one;
				one.push_back(entry);
				ResolveEntryIcons(one);
				entry.icon = one[0].icon;
				entry.iconLarge = one[0].iconLarge;
			}
			// 驱动器容量会随使用变化，刷新时必须跟着扫描结果走。
			entry.totalBytes = current.totalBytes;
			entry.freeBytes = current.freeBytes;
			if (contentChanged)
			{
				entry.imageW = -1;
				entry.imageH = -1;
			}
			if (old.isDir != current.isDir)
			{
				entry.icon = 0;
				entry.iconLarge = 0;
			}
		}
		merged.push_back(std::move(entry));
	}

	if (merged.size() != oldEntries.size()) structuralChange = true;
	if (!structuralChange)
	{
		for (size_t i = 0; i < merged.size(); ++i)
		{
			if (_wcsicmp(merged[i].path.c_str(), oldEntries[i].path.c_str()) != 0)
			{
				structuralChange = true;
				break;
			}
		}
	}

	if (!newEntries.empty())
	{
		ResolveEntryIcons(newEntries);
		for (size_t i = 0; i < newIndices.size(); ++i)
		{
			merged[newIndices[i]].icon = newEntries[i].icon;
			merged[newIndices[i]].iconLarge = newEntries[i].iconLarge;
		}
	}
}

void HandleScanMessage(LPARAM lParam)
{
	ScanResult* result = (ScanResult*)lParam;
	if (!result) return;

	if (result->generation == g.generation && _wcsicmp(result->path.c_str(), g.path.c_str()) == 0)
	{
		std::vector<std::wstring> selectedPaths;
		std::wstring leadPath;
		std::wstring anchorPath;
		for (int i = 0; i < (int)g.entries.size(); ++i)
		{
			if (i == g.lead) leadPath = g.entries[i].path;
			if (i == g.anchor) anchorPath = g.entries[i].path;
			if (i < (int)g.sel.size() && g.sel[i]) selectedPaths.push_back(g.entries[i].path);
		}
		std::wstring selectPath = g.selectAfterScan;

		if (!g.filter.empty())
		{
			// 搜索结果是递归扫描的扁平列表，沿用原来的整体替换；
			// 普通目录 F5 走下面的路径合并，保持视图不重建。
			g.directoryEntries = std::move(result->entries);
			ResolveEntryIcons(g.directoryEntries);
			g.entries.clear();
			g.sel.assign(g.entries.size(), 0);
			g.visible.clear();
			g.lead = -1;
			g.anchor = -1;
			g.scanning = false;
			g.selectAfterScan.clear();
			RequestVisibleThumbs();
			ScheduleSearch();
			delete result;
			return;
		}

		bool structuralChange = false;
		bool visualChange = false;
		std::vector<Entry> merged;
		MergeScanEntries(g.entries, result->entries, merged, structuralChange, visualChange);
		g.directoryEntries = std::move(merged);
		g.entries = g.directoryEntries;

		g.sel.assign(g.entries.size(), 0);
		g.lead = -1;
		g.anchor = -1;

		std::vector<std::wstring> restorePaths;
		if (!selectPath.empty()) restorePaths.push_back(selectPath);
		else restorePaths = selectedPaths;
		for (const std::wstring& path : restorePaths)
		{
			for (int i = 0; i < (int)g.entries.size(); ++i)
			{
				if (_wcsicmp(g.entries[i].path.c_str(), path.c_str()) == 0)
				{
					g.sel[i] = 1;
					if (g.lead < 0) g.lead = i;
					break;
				}
			}
		}
		if (g.lead < 0 && !leadPath.empty())
		{
			for (int i = 0; i < (int)g.entries.size(); ++i)
			{
				if (_wcsicmp(g.entries[i].path.c_str(), leadPath.c_str()) == 0)
				{
					g.lead = i;
					break;
				}
			}
		}
		if (!anchorPath.empty())
		{
			for (int i = 0; i < (int)g.entries.size(); ++i)
			{
				if (_wcsicmp(g.entries[i].path.c_str(), anchorPath.c_str()) == 0)
				{
					g.anchor = i;
					break;
				}
			}
		}
		if (g.anchor < 0) g.anchor = g.lead;
		g.selectAfterScan.clear();
		g.scanning = false;

		// 内容已知后再决定视图：图片/视频为主的目录切大图标。
		ApplyAutoMediaView();

		if (structuralChange)
		{
			g.hoverItem = -1;
			g.dropItem = -1;
			g.marqueeActive = false;
			g.marqueeRect = RECT{};
			g.marqueeBase.clear();
			RebuildVisible();
			ClampScroll();
			if (g.lead >= 0)
			{
				for (int i = 0; i < (int)g.visible.size(); ++i)
				{
					if (g.visible[i] == g.lead)
					{
						EnsureVisible(i);
						break;
					}
				}
			}
		}
		else if (visualChange)
		{
			g.listLayoutValid = false;
			g.iconLabelRowsValid = false;
		}

		if (structuralChange || visualChange)
		{
			RequestVisibleThumbs();
			if (g.hwnd) InvalidateAll();
		}
	}
	delete result;
}
