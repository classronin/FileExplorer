#include "filesystem/filesystem.h"
#include "core/model.h"

#include <shobjidl.h>

#include <algorithm>
#include <map>
#include <mutex>

int ShellIconIndex(const std::wstring& path, bool large)
{
	SHFILEINFOW info{};
	UINT flags = SHGFI_SYSICONINDEX | (large ? SHGFI_LARGEICON : SHGFI_SMALLICON);
	if (SHGetFileInfoW(ApiPath(path).c_str(), 0, &info, sizeof(info), flags))
		return info.iIcon;
	return 0;
}

// 按扩展名缓存图标：小/大两套索引分别缓存，索引只能用于对应尺寸的系统图像列表。
static std::map<std::wstring, int> gSmallIconCache;
static std::map<std::wstring, int> gLargeIconCache;
static std::map<std::wstring, int> gPathIconCache;
static std::map<std::wstring, HBITMAP> gShellIconImageCache;
static std::mutex gIconCacheMutex;

void InvalidateIconCache()
{
	std::lock_guard<std::mutex> lock(gIconCacheMutex);
	gSmallIconCache.clear();
	gLargeIconCache.clear();
	gPathIconCache.clear();
	for (auto& item : gShellIconImageCache)
		if (item.second) DeleteObject(item.second);
	gShellIconImageCache.clear();
}

// 大图标（96px）直接用 Shell 自己按该尺寸渲染的位图：IShellItemImageFactory
// 返回预乘 alpha 的 32bpp 图，和资源管理器「查看 → 大图标」同源同像素，
// 不再由本进程把 256px 图重采样成 96px（那条路怎么调核都对不上资源管理器）。
HBITMAP CachedShellIconBitmap(const std::wstring& path, int px)
{
	if (px <= 0 || path.empty()) return nullptr;
	std::wstring key = path + L"|" + std::to_wstring(px);
	{
		std::lock_guard<std::mutex> lock(gIconCacheMutex);
		auto found = gShellIconImageCache.find(key);
		if (found != gShellIconImageCache.end()) return found->second;
	}

	IShellItemImageFactory* factory = nullptr;
	if (FAILED(SHCreateItemFromParsingName(ApiPath(path).c_str(), nullptr, IID_PPV_ARGS(&factory))) || !factory)
		return nullptr;
	SIZE size{ px, px };
	HBITMAP bitmap = nullptr;
	HRESULT hr = factory->GetImage(size, SIIGBF_ICONONLY, &bitmap);
	factory->Release();
	if (FAILED(hr) || !bitmap) return nullptr;

	// 尺寸不对（个别类型 Shell 只有小图）就不接管，交回原路径。
	BITMAP info{};
	if (!GetObjectW(bitmap, sizeof(info), &info) || info.bmWidth != px || info.bmHeight != px)
	{
		DeleteObject(bitmap);
		return nullptr;
	}

	std::lock_guard<std::mutex> lock(gIconCacheMutex);
	if (gShellIconImageCache.size() > 256)
	{
		for (auto& item : gShellIconImageCache)
			if (item.second) DeleteObject(item.second);
		gShellIconImageCache.clear();
	}
	gShellIconImageCache[key] = bitmap;
	return bitmap;
}

int CachedIconIndex(const Entry& entry, bool large)
{
	std::lock_guard<std::mutex> lock(gIconCacheMutex);
	std::map<std::wstring, int>& cache = large ? gLargeIconCache : gSmallIconCache;
	std::wstring key;
	// 盘符根目录（C:\）：图标与具体盘有关，必须让 shell 真正解析这条路径。
	// 走下面的 <dir> 共享键 + SHGFI_USEFILEATTRIBUTES 只会得到通用文件夹图标，
	// 驱动器页就会每个盘都一样。
	if (entry.path.size() == 3 && entry.path[1] == L':' &&
		(entry.path[2] == L'\\' || entry.path[2] == L'/'))
	{
		std::wstring driveKey = (large ? L"D|L|" : L"D|S|") + entry.path;
		auto found = gPathIconCache.find(driveKey);
		if (found != gPathIconCache.end()) return found->second;
		int index = ShellIconIndex(entry.path, large);
		gPathIconCache[driveKey] = index;
		return index;
	}
	if (entry.isDir)
	{
		key = large ? L"<dir>L" : L"<dir>";
	}
	else
	{
		std::wstring ext = ExtensionOf(entry.name);
		// 可执行文件、快捷方式、图标文件的图标与具体文件有关，不能按扩展名合并。
		if (ext == L".exe" || ext == L".lnk" || ext == L".ico")
		{
			std::wstring key = (large ? L"P|L|" : L"P|S|") + entry.path;
			auto found = gPathIconCache.find(key);
			if (found != gPathIconCache.end()) return found->second;
			int index = ShellIconIndex(entry.path, large);
			gPathIconCache[key] = index;
			return index;
		}
		key = large ? ext + L"L" : ext;
	}

	auto found = cache.find(key);
	if (found != cache.end()) return found->second;

	SHFILEINFOW info{};
	UINT flags = SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES |
		(large ? SHGFI_LARGEICON : SHGFI_SMALLICON);
	DWORD attrs = entry.isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
	// SHGFI_USEFILEATTRIBUTES 不访问磁盘，pszPath 用名称/扩展名即可。
	SHGetFileInfoW(entry.name.c_str(), attrs, &info, sizeof(info), flags);
	cache[key] = info.iIcon;
	return info.iIcon;
}

void ResolveEntryIcons(std::vector<Entry>& entries)
{
	// 必须在 UI 线程调用：先固定两套系统图像列表，再取索引，避免跨线程/跨列表混用。
	SmallIcons();
	LargeIcons();
	for (Entry& entry : entries)
	{
		entry.icon = CachedIconIndex(entry, false);
		entry.iconLarge = CachedIconIndex(entry, true);
	}
}

static HIMAGELIST gSmall = nullptr;
static HIMAGELIST gLarge = nullptr;

HIMAGELIST SmallIcons()
{
	if (!gSmall)
	{
		SHFILEINFOW info{};
		gSmall = (HIMAGELIST)SHGetFileInfoW(L"C:\\", 0, &info, sizeof(info),
			SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
	}
	return gSmall;
}

HIMAGELIST LargeIcons()
{
	if (!gLarge)
	{
		SHFILEINFOW info{};
		gLarge = (HIMAGELIST)SHGetFileInfoW(L"C:\\", 0, &info, sizeof(info),
			SHGFI_SYSICONINDEX | SHGFI_LARGEICON);
	}
	return gLarge;
}

void ReleaseIconLists()
{
	// 系统图标列表由 shell 持有，这里只清空本地缓存指针。
	InvalidateIconCache();
	gSmall = nullptr;
	gLarge = nullptr;
}
