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
#include <string>
#include <unordered_set>
#include <vector>
std::wstring LowerSearch(const std::wstring& value)
{
	std::wstring result = value;
	for (wchar_t& ch : result) ch = (wchar_t)towlower(ch);
	return result;
}

void SearchDirectoryTree(const std::wstring& dir, const std::wstring& needle,
	const std::wstring& prefix, std::vector<Entry>& out, int depth)
{
	if (depth > 32 || out.size() >= 4000) return;
	// 每一层、每一条都看一眼是否已被新请求作废：大目录递归要跑几十秒，
	// 这期间用户很可能已经进了别的目录，继续跑只会把那条目录的扫描堵在后面。
	if (JobStale()) return;
	std::vector<Entry> entries = ScanDirectory(dir);
	for (const Entry& item : entries)
	{
		if (out.size() >= 4000) return;
		if (JobStale()) return;
		std::wstring relative = prefix.empty() ? item.name : prefix + L"\\" + item.name;
		if (LowerSearch(item.name).find(needle) != std::wstring::npos)
		{
			Entry hit = item;
			// display 不再拼"子目录\文件名"：搜索结果每行上面显示名称，
			// 下面显示它所在的路径，所以这里直接存父目录的绝对路径。
			hit.display = dir;
			out.push_back(std::move(hit));
		}

		if (item.isDir)
		{
			DWORD attrs = GetFileAttributesW(ApiPath(item.path).c_str());
			if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
				SearchDirectoryTree(item.path, needle, relative, out, depth + 1);
		}
	}
}

void HandleSearchMessage(LPARAM lParam)
{
	SearchResult* result = (SearchResult*)lParam;
	if (!result) return;

	if (result->generation == g.searchGeneration &&
		_wcsicmp(result->path.c_str(), g.path.c_str()) == 0 &&
		result->query == g.filter)
	{
		ApplySearchEntries(std::move(result->entries));
	}
	delete result;
}
