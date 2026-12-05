#pragma once
#include "core/model.h"

std::wstring Trim(const std::wstring& value);
bool PathExists(const std::wstring& path);
bool IsDirectory(const std::wstring& path);
// path 是否等于 root 或落在 root 里面（大小写不敏感、按分隔符算边界，"C:\ab" 不算 "C:\a" 的子目录）。
bool PathIsUnder(const std::wstring& root, const std::wstring& path);
// 交给 Win32 文件 API 之前过一遍：绝对路径统一加 \\?\ 前缀，长路径才打得开。
std::wstring ApiPath(const std::wstring& path);
// ApiPath 的反向操作：输入侧剥掉 \\?\ / \\?\UNC\ / \\.\，界面上不留前缀。
std::wstring StripApiPrefix(const std::wstring& path);
std::wstring NormalizeDir(const std::wstring& input);
// 只给地址栏显示用：>= MAX_PATH 的长路径退化成 8.3 短名（和资源管理器一致）。
// 返回结果绝不能拿去调文件 API，也不能写进 g.path。
std::wstring DisplayPath(const std::wstring& path);
std::wstring ParentOf(const std::wstring& path);
std::wstring LeafLabel(const std::wstring& path);
std::wstring JoinPath(const std::wstring& dir, const std::wstring& name);
std::wstring FormatSize(uint64_t size);
std::wstring FormatTime(const FILETIME& ft);

std::vector<Entry> ScanDirectory(const std::wstring& path);
int ShellIconIndex(const std::wstring& path, bool large);
HIMAGELIST SmallIcons();
HIMAGELIST LargeIcons();
void ReleaseIconLists();

std::wstring ExtensionOf(const std::wstring& name);
bool IsImageFile(const std::wstring& name);
bool IsVideoFile(const std::wstring& name);
// "驱动器"虚拟目录：只用 Win32 枚举盘符、卷标、容量，不碰 Shell 命名空间。
std::vector<Entry> ScanDrives();
// durationSec 非空时，视频会顺带取时长（秒）。
bool ImageDimensions(const std::wstring& path, int& width, int& height, int* durationSec = nullptr);
std::wstring FormatDuration(int seconds);
bool HasInvalidNameChar(const std::wstring& name);

struct ThumbPayload
{
	std::wstring path;
	int size = 0;
	uint64_t stamp = 0;
	int width = 0;
	int height = 0;
	int contentX = 0;
	int contentY = 0;
	int contentW = 0;
	int contentH = 0;
	std::vector<uint32_t> pixels;
	// true = 只是 Shell 图标（没取到真缩略图）。这种图不能进磁盘缓存，
	// 否则一次临时失败会被永久固化成"这个视频没有缩略图"。
	bool iconFallback = false;
};

void StartWorker();
void StopWorker();
void RequestScan(const std::wstring& path, uint64_t generation);
void RequestSearch(const std::wstring& path, const std::wstring& query, uint64_t generation);
// 声明"当前有效的搜索请求"：离开搜索视图（导航/清空搜索框）时调用，
// 让正在跑的递归搜索立刻停下，把工作线程让给新目录的扫描。
void SetLiveSearchGeneration(uint64_t generation);
void RequestThumb(const std::wstring& path, int size, uint64_t fileSize, uint64_t stamp);
bool ThumbPending(const std::wstring& path, int size);
int ThumbPendingCount();
bool ThumbFailed(const std::wstring& path, int size);
// 手上那张图明显小于目标尺寸（如系统缓存只有 96 的旧图，被当 144 用）。
bool ThumbUndersized(const Thumb& thumb, int size);
// 补正确尺寸的抽取：每个条目每视图只补一次。
bool ThumbUpgradeTried(const std::wstring& path, int size);
void MarkThumbUpgradeTried(const std::wstring& path, int size);
// stamp 非 0 时按「文件大小+修改时间」校验，过期缩略图视为不存在。
Thumb* FindThumb(const std::wstring& path, int size, uint64_t stamp = 0);
// 绘制用：不校验时间戳，新图到达前继续显示旧预览。
Thumb* FindThumbAny(const std::wstring& path, int size);
// UI 线程：只查系统缩略图缓存（WTS_INCACHEONLY），命中就直接进内存表。
// 目的是让已经缓存过的目录"打开即出图"，不先闪一下文件图标。
// 每个视图内每条目只试一次；单次超过几毫秒就整体停用，避免卡界面。
bool SyncCachedThumb(const std::wstring& path, int size, uint64_t stamp);
// 丢弃某个路径在内存与磁盘上的全部缩略图（目录内容变化时用）。
void InvalidateThumbForPath(const std::wstring& path);
// 目录内容变化：刷新条目时间戳并丢弃该目录缩略图，只重绘列表。
void ApplyChildThumbChanges(const std::vector<std::wstring>& paths);
void ClearThumbs();
void RenameThumbPathsInMemory(const std::wstring& oldPath, const std::wstring& newPath, bool directory);
void RequestDimension(const std::wstring& path);
bool DimensionPending(const std::wstring& path);
// 排队中且未超时（提示框据此区分"读取中…"和"未知"）。
bool DimensionReading(const std::wstring& path);
void HandleDimensionMessage(LPARAM lParam);

// 文件夹体积：后台单线程统计 + 持久化缓存（FileExplorer.data\cache\sizes.db）。
// 悬停命中缓存立刻给值，同时后台用 1 次 GetFileAttributesExW 校验是否过期。
struct FolderSizeResult
{
	std::wstring path;
	uint64_t size = 0;
	bool partial = false;   // true = 遍历途中的下界，false = 最终值
};
// 启动时预热缓存（整表读进内存），首次悬停就不用等磁盘。
void StartFolderSizeCache();
void RequestFolderSize(const std::wstring& path);
bool FolderSizeCached(const std::wstring& path, uint64_t& size);
void HandleFolderSizeMessage(LPARAM lParam);

void HandleScanMessage(LPARAM lParam);
void HandleSearchMessage(LPARAM lParam);
void HandleThumbMessage(LPARAM lParam);

bool ThumbCacheOpen();
void ThumbCacheClose();
void ThumbCachePruneNow();
// size 是缩略图的目标像素；缓存按「路径 + 尺寸」区分，
// 否则大图标（96）存进去的图会被超大图标（256）当成自己的图取走，画面就糊了。
bool ThumbCacheLoad(const std::wstring& path, uint64_t fileSize, uint64_t stamp, int size,
	ThumbPayload& payload);
bool ThumbCacheStore(const std::wstring& path, uint64_t fileSize, uint64_t stamp, const ThumbPayload& payload);
void ThumbCacheRenamePath(const std::wstring& oldPath, const std::wstring& newPath, bool directory);
void ThumbCacheInvalidate(const std::wstring& path);
void ComputeThumbContent(const std::vector<uint32_t>& pixels, int width, int height,
	int& x, int& y, int& w, int& h);

// 目录身份：卷序列号 + 128 位文件 id（GetFileInformationByHandleEx(FileIdInfo)）。
// 改名、移动都不改这两个值，所以它能回答"这是不是同一个目录"。
// 一次导航里只取一次，快照与视图两条查询共用，别让每次导航多开一个句柄。
struct DirIdentity
{
	bool ok = false;
	uint64_t volume = 0;
	uint8_t id[16] = {};
};
DirIdentity QueryDirIdentity(const std::wstring& path);

bool DirCacheLoad(const std::wstring& path, std::vector<Entry>& entries);
bool DirCacheLoad(const std::wstring& path, const DirIdentity& identity, std::vector<Entry>& entries);
bool DirCacheStore(const std::wstring& path, const std::vector<Entry>& entries);
void DirCacheInvalidate(const std::wstring& path);
void DirCacheClearAll();
bool DirViewLoad(const std::wstring& path, int& view);
bool DirViewLoad(const std::wstring& path, const DirIdentity& identity, int& view);
void DirViewStore(const std::wstring& path, int view);
void DirViewStore(const std::wstring& path, int view, const DirIdentity& identity);
void DirCacheClose();

int CachedIconIndex(const Entry& entry, bool large);
// 大图标（96px）用：Shell 按请求尺寸直接渲染的图标位图，尺寸不符/失败返回 nullptr。
HBITMAP CachedShellIconBitmap(const std::wstring& path, int px);
void ResolveEntryIcons(std::vector<Entry>& entries);
void InvalidateIconCache();
