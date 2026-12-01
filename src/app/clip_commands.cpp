#include "app/app.h"
#include "ui/pane.h"
#include "app/file_ops_internal.h"
#include "core/model.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "platform/platform.h"
#include "ui/ui.h"

#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <vector>
void SetFileClipboard(const std::vector<std::wstring>& paths)
{
	if (paths.empty()) return;

	size_t characters = 1;
	for (const std::wstring& path : paths) characters += path.size() + 1;
	SIZE_T bytes = sizeof(DROPFILES) + characters * sizeof(wchar_t);

	HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
	if (!memory) return;

	DROPFILES* drop = (DROPFILES*)GlobalLock(memory);
	if (!drop)
	{
		GlobalFree(memory);
		return;
	}
	drop->pFiles = sizeof(DROPFILES);
	drop->fWide = TRUE;

	wchar_t* cursor = (wchar_t*)((BYTE*)drop + sizeof(DROPFILES));
	for (const std::wstring& path : paths)
	{
		memcpy(cursor, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
		cursor += path.size() + 1;
	}
	*cursor = 0;
	GlobalUnlock(memory);

	if (OpenClipboard(g.hwnd))
	{
		EmptyClipboard();
		if (!SetClipboardData(CF_HDROP, memory)) GlobalFree(memory);
		CloseClipboard();
	}
	else
	{
		GlobalFree(memory);
	}
}

std::vector<std::wstring> ClipboardFileList()
{
	std::vector<std::wstring> paths;
	if (!OpenClipboard(g.hwnd)) return paths;
	HANDLE data = GetClipboardData(CF_HDROP);
	if (data)
	{
		HDROP drop = (HDROP)data;
		UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
		for (UINT i = 0; i < count; ++i)
		{
			UINT length = DragQueryFileW(drop, i, nullptr, 0);
			std::wstring path(length + 1, L'\0');
			DragQueryFileW(drop, i, &path[0], length + 1);
			path.resize(length);
			paths.push_back(path);
		}
	}
	CloseClipboard();
	return paths;
}

void CopySelection(bool cut)
{
	std::vector<std::wstring> paths = SelectedPaths();
	if (paths.empty()) return;
	g.clip = paths;
	g.cut = cut;
	g.clipVersion += 1;
	SetFileClipboard(paths);
	SetStatus(cut ? L"已剪切" : L"已复制");
	if (g.hwnd) InvalidateAll();
}

void PasteClipboard()
{
	std::vector<std::wstring> paths = ClipboardFileList();
	bool cut = g.cut && paths == g.clip;
	if (paths.empty())
	{
		SetStatus(L"剪贴板里没有文件", true);
		return;
	}
	std::vector<bool> sourceDirs;
	std::vector<std::wstring> destinations;
	std::vector<bool> destinationFree;
	sourceDirs.reserve(paths.size());
	destinations.reserve(paths.size());
	destinationFree.reserve(paths.size());
	for (const std::wstring& path : paths)
	{
		sourceDirs.push_back(IsDirectory(path));
		std::wstring destination = JoinPath(g.path, LeafLabel(path));
		destinations.push_back(destination);
		destinationFree.push_back(!PathExists(destination));
	}

	bool aborted = false;
	bool ok = ShellFileOp(cut ? FO_MOVE : FO_COPY, paths, g.path, 0, &aborted);

	bool changed = false;
	std::vector<std::wstring> remaining;
	remaining.reserve(paths.size());
	for (size_t i = 0; i < paths.size(); ++i)
	{
		bool sourceExists = PathExists(paths[i]);
		bool destinationExists = PathExists(destinations[i]);
		if (!sourceExists || (destinationFree[i] && destinationExists)) changed = true;
		if (sourceExists) remaining.push_back(paths[i]);
	}

	if (aborted)
	{
		if (cut)
		{
			g.clip = remaining;
			g.cut = !remaining.empty();
			g.clipVersion += 1;
		}
		// 用户在“名称相同”等对话框点取消时，未发生任何文件变化，不重扫列表。
		// 已经落盘的那部分仍然要选中——取消只取消剩下的。
		g.pasteSelectArmed = changed;
		g.pasteSelectPaths.clear();
		for (size_t i = 0; i < destinations.size(); ++i)
		{
			if (PathExists(destinations[i])) g.pasteSelectPaths.push_back(destinations[i]);
		}
		if (changed) Refresh(false, true, true);
		SetStatus(cut ? L"已取消移动" : L"已取消复制");
		return;
	}

	if (ok && cut)
	{
		for (size_t i = 0; i < paths.size(); ++i)
		{
			if (!PathExists(paths[i]) && PathExists(destinations[i]))
				MoveThumbCache(paths[i], destinations[i], sourceDirs[i]);
		}
		g.clip.clear();
		g.cut = false;
		g.clipVersion += 1;
	}
	// 先置标记再 Refresh：扫描是异步的，标记必须在结果回来之前就位。
	// 只置标记，不在这里猜目标名——真正选中在 worker_scan.cpp 按"新增项"做，
	// 这样重名被 Shell 改成"文件 (2).ext"也能选中。
	g.pasteSelectArmed = (changed || ok);
	g.pasteSelectPaths.clear();
	for (size_t i = 0; i < destinations.size(); ++i)
	{
		// 覆盖粘贴（同名替换）不会产生"新增项"，用目标路径兜底，保证也被选中。
		if (PathExists(destinations[i])) g.pasteSelectPaths.push_back(destinations[i]);
	}
	if (changed || ok) Refresh(false, true, true);
	if (ok) SetStatus(cut ? L"已移动" : L"已复制");
	else SetStatus(cut ? L"移动未完成" : L"复制未完成", true);
}

