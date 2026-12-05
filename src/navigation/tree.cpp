#include "navigation/navigation.h"
#include "core/model.h"
#include "filesystem/filesystem.h"
#include "platform/platform.h"
#include "ui/ui.h"
#include "ui/pane.h"

#include <algorithm>

// ---------------------------------------------------------------------------
//  目录树（第 171 条）
//
//  数据挂在 App::dirNodes 上，键是完整路径，跨标签共享：两个标签钉同一个根目录时，
//  展开状态只有一份。标签本身只记 treeRoot（钉住的根），不记树。
//
//  参照：
//  - `winsiderss/systeminformer` `phlib/include/treenew.h`：节点带 Expanded 位、
//    扁平行号 Index、深度 Level、IsLeaf；子节点由 GetChildren 回调懒取。
//  - `Koimsurai/Arke` `crates/app/src/workspace/sidebar/tree.rs`：open 是 HashSet<PathBuf>，
//    按路径记展开，不按行号。
//  - 本工程原来的 `Tab::children` 只有一层（第 167 条），存不下"A/B 开、A/C 关"。
// ---------------------------------------------------------------------------

namespace
{
// 一层最多列多少个子目录：几千个会把面板撑成一片（和第 167 条同一个上限）。
const size_t kMaxChildren = 200;
// 一次枚举里最多给多少个子目录探测"有没有下一层"，超出的按"有"处理（照样能点开）。
const size_t kMaxProbe = 200;
// 递归深度上限：目录联接（junction）可以指回祖先，不能让它把递归撑爆。
const int kMaxDepth = 64;

std::wstring PatternOf(const std::wstring& path)
{
	std::wstring dir = path;
	if (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
	return ApiPath(JoinPath(dir, L"*"));
}
}

DirNode* FindDirNode(const std::wstring& path)
{
	if (path.empty()) return nullptr;
	auto it = g.dirNodes.find(path);
	return it == g.dirNodes.end() ? nullptr : &it->second;
}

// 这一层有没有子目录。FindFirstFile 走一条就停：只认目录，跳过 "." 与 ".."。
static bool ProbeHasSubdir(const std::wstring& path)
{
	WIN32_FIND_DATAW data{};
	HANDLE find = FindFirstFileExW(PatternOf(path).c_str(), FindExInfoBasic, &data,
		FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (find == INVALID_HANDLE_VALUE)
	{
		find = FindFirstFileExW(PatternOf(path).c_str(), FindExInfoStandard, &data,
			FindExSearchNameMatch, nullptr, 0);
	}
	if (find == INVALID_HANDLE_VALUE) return false;
	bool found = false;
	do
	{
		if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
		if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
		found = true;
		break;
	} while (FindNextFileW(find, &data));
	FindClose(find);
	return found;
}

void EraseDirSubtree(const std::wstring& path)
{
	if (path.empty()) return;
	for (auto it = g.dirNodes.begin(); it != g.dirNodes.end();)
	{
		if (_wcsicmp(it->first.c_str(), path.c_str()) == 0 || PathIsUnder(path, it->first))
			it = g.dirNodes.erase(it);
		else
			++it;
	}
}

void LoadDirNode(const std::wstring& path)
{
	if (path.empty()) return;
	DirNode& node = g.dirNodes[path];

	std::vector<std::wstring> fresh;
	std::vector<Entry> entries = ScanDirectory(path);
	fresh.reserve(entries.size());
	for (const Entry& entry : entries)
	{
		if (entry.isDir) fresh.push_back(entry.path);
	}
	std::sort(fresh.begin(), fresh.end(),
		[](const std::wstring& left, const std::wstring& right)
		{
			return _wcsicmp(left.c_str(), right.c_str()) < 0;
		});

	// 上次这一层有、这次没有：那个目录被删了（或改名了）。它和它下面的数据一起清（第 171 条）。
	for (const std::wstring& old : node.children)
	{
		bool stillThere = std::binary_search(fresh.begin(), fresh.end(), old,
			[](const std::wstring& left, const std::wstring& right)
			{
				return _wcsicmp(left.c_str(), right.c_str()) < 0;
			});
		if (!stillThere) EraseDirSubtree(old);
	}

	if (fresh.size() > kMaxChildren) fresh.resize(kMaxChildren);
	node.children.swap(fresh);
	node.loaded = true;
	node.hasChildren = !node.children.empty();
	node.probed = true;
	node.revision += 1;

	// 给这一层的每个子目录标一个"有没有下一层"，箭头才画得对，而不用在绘制里去碰磁盘。
	size_t probes = 0;
	for (const std::wstring& child : node.children)
	{
		DirNode& childNode = g.dirNodes[child];
		if (childNode.loaded) continue;
		if (!childNode.probed)
		{
			childNode.probed = true;
			childNode.hasChildren = probes < kMaxProbe ? ProbeHasSubdir(child) : true;
			++probes;
		}
	}
}

// 只问一句"这一层有没有子目录"，结果记进节点（第 173 条）。
// 空目录不该画箭头：以前未知一律给箭头，点开才发现里面什么都没有，箭头是假的。
void EnsureDirProbed(const std::wstring& path)
{
	if (path.empty() || IsDrivesPath(path)) return;
	DirNode& node = g.dirNodes[path];
	if (node.loaded || node.probed) return;
	node.hasChildren = ProbeHasSubdir(path);
	node.probed = true;
}

bool DirExpandable(const std::wstring& path)
{
	DirNode* node = FindDirNode(path);
	if (!node) return false;            // 没问过就当没有：箭头宁可不画，也不给假按钮
	if (node->loaded) return !node->children.empty();
	if (node->probed) return node->hasChildren;
	// 走到这里说明有人绕过 EnsureDirProbed 直接问：现问一次，别返回一个没根据的答案。
	node->hasChildren = ProbeHasSubdir(path);
	node->probed = true;
	return node->hasChildren;
}

void SetDirOpen(const std::wstring& path, bool open)
{
	if (path.empty()) return;
	DirNode& node = g.dirNodes[path];
	// 第一次展开才枚举；已经枚举过就直接开，不重复扫盘。
	if (open && !node.loaded) LoadDirNode(path);
	node.open = open;
	node.revision += 1;
}

void ToggleDirOpen(const std::wstring& path)
{
	if (path.empty()) return;
	DirNode* node = FindDirNode(path);
	SetDirOpen(path, !(node && node->open));
	ClampSidebarScroll();
	SaveSession();
	if (g.hwnd) InvalidateAll();
}

void PruneDirNodes()
{
	if (g.dirNodes.empty()) return;
	for (auto it = g.dirNodes.begin(); it != g.dirNodes.end();)
	{
		bool keep = false;
		for (const Tab& tab : g.tabs)
		{
			if (tab.treeRoot.empty()) continue;
			if (_wcsicmp(it->first.c_str(), tab.treeRoot.c_str()) == 0 ||
				PathIsUnder(tab.treeRoot, it->first))
			{
				keep = true;
				break;
			}
		}
		if (keep) ++it;
		else it = g.dirNodes.erase(it);
	}
}

static void CollectOpenDirsAt(const std::wstring& dir, int depth, std::vector<std::wstring>& out)
{
	if (dir.empty() || depth > kMaxDepth) return;
	DirNode* node = FindDirNode(dir);
	if (!node || !node->open) return;
	out.push_back(dir);
	if (!node->loaded) return;
	for (const std::wstring& child : node->children)
		CollectOpenDirsAt(child, depth + 1, out);
}

void CollectOpenDirs(const std::wstring& root, std::vector<std::wstring>& out)
{
	CollectOpenDirsAt(root, 0, out);
}
