#include "filesystem/filesystem.h"
#include "ui/pane.h"
#include "filesystem/worker_internal.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "ui/ui.h"

#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// 扫描和搜索共用一条工作线程（见 WorkerLoop）。正在跑的递归搜索在大目录上可能
// 要几秒到几十秒，这期间进入别的目录的扫描只能排在它后面，退回目录时列表就长
// 时间空白（旧结果反正会被 generation 判废，纯白跑）。这里把"最新一次请求的
// generation"发布成原子值，工作线程在自己的循环里比对：一旦落后就立刻放弃，
// 把线程让给新请求。
static std::atomic<uint64_t> gLiveScanGeneration{0};
static std::atomic<uint64_t> gLiveSearchGeneration{0};
static int gRunningKind = 0;             // 仅工作线程写：0=扫描 1=搜索
static uint64_t gRunningGeneration = 0;  // 仅工作线程写

void SetLiveSearchGeneration(uint64_t generation)
{
	gLiveSearchGeneration.store(generation, std::memory_order_relaxed);
}

bool JobStale()
{
	uint64_t live = gRunningKind == 1
		? gLiveSearchGeneration.load(std::memory_order_relaxed)
		: gLiveScanGeneration.load(std::memory_order_relaxed);
	return gRunningGeneration != live;
}

namespace
{
enum JobKind { JobScan, JobThumb, JobSearch, JobDimension };

struct Job
{
	JobKind kind = JobScan;
	std::wstring path;
	std::wstring query;
	uint64_t generation = 0;
	int size = 0;
	uint64_t fileSize = 0;
	uint64_t stamp = 0;
	bool force = false;
};

std::thread gThread;
std::mutex gMutex;
std::condition_variable gCv;
std::deque<Job> gJobs;
// 缩略图单独一条队列 + 线程池。Shell 抽视频帧一次几百毫秒到两秒，
// 和扫描挤在一条线程上时，列表里晚到的条目要等前面全部抽完才出现，
// 看起来就是"有的视频有缩略图、有的没有"。并发抽帧才是 Explorer 的做法。
std::vector<std::thread> gThumbThreads;
std::condition_variable gThumbCv;
std::deque<Job> gThumbJobs;
// 尺寸/时长同样单独一条队列：读它要走 Shell 属性处理器，正在被写入、加锁或
// 放在云端的视频会把一次调用拖到几百毫秒以上。挤在扫描线程上时，同屏其它视频
// 乃至换目录都得排在它后面，用户看到的就是"别的视频也一直在读取中"。
std::vector<std::thread> gDimensionThreads;
std::condition_variable gDimensionCv;
std::deque<Job> gDimensionJobs;
std::unordered_map<std::wstring, ULONGLONG> gDimensionStart;   // 小写路径 → 排队时刻
// 超过这么久还没回来，提示框就从"读取中…"改成"未知"，结果晚到再原地替换。
constexpr ULONGLONG kDimensionReadTimeoutMs = 2500;
bool gQuit = false;
bool gStarted = false;

std::unordered_set<std::wstring> gPending;
// 本视图内确认取不到缩略图的条目（同尺寸）。进目录/刷新时清空，不跨目录记忆：
// Explorer 与 Explorer++ 都不做"失败重试循环"，靠的是下次进目录再抽一次。
// 记的是"失败了几次"而不是"失败过"：用户装好缩略图扩展（例如 Icaros 接管 .webp）
// 之后，不需要重启程序——同一视图内再给两次机会就能自己长出来。
constexpr int kThumbFailLimit = 2;
std::unordered_map<std::wstring, int> gFailed;
// "这张图比目标尺寸小、已经补过一次正确尺寸的抽取"：每个条目每视图只补一次，
// 免得 Shell 就是只能给这么小时，每帧都重排一次任务。
std::unordered_set<std::wstring> gUpgrade;
std::unordered_set<std::wstring> gDimensionPending;
// 已经问过的路径（小写）。取不到时长/分辨率也算问过，否则每次重绘都会重新排队。
std::unordered_set<std::wstring> gDimensionDone;
// 需要绕过系统缩略图缓存、强制重新抽取的路径（小写）。
std::unordered_set<std::wstring> gForceThumb;

// 首帧同步探测（WTS_INCACHEONLY）的状态，只在 UI 线程使用。
std::unordered_set<std::wstring> gSyncProbeTried;
int gSyncProbeCount = 0;
bool gSyncProbeStop = false;
constexpr int kSyncProbeLimit = 96;          // 每个视图最多试这么多条目
constexpr ULONGLONG kSyncProbeBudgetMs = 8;  // 单次超过这个耗时就整视图停用，宁可不查也不能卡

std::wstring LowerKey(const std::wstring& value)
{
	std::wstring key = value;
	for (wchar_t& ch : key) ch = (wchar_t)towlower(ch);
	return key;
}

// 并发抽帧线程数。Shell 抽帧在代理进程里跑，占的是它的 CPU；
// 4 条和资源管理器一屏的量级相当，再多只会让慢盘排队更长。
constexpr int kThumbThreads = 4;
// 尺寸读取是纯属性查询（几十毫秒），两条就够；再多只是让被锁住的视频占更多线程。
constexpr int kDimensionThreads = 2;

void WorkerLoop()
{
	// 失败也继续：扫描、排序、读尺寸都不依赖 COM，依赖 COM 的那几步各自有失败分支。
	// 但返回值必须收下——被忽略的 CoInitializeEx 会被分析器点名（C6031），退出时也不能乱 CoUninitialize。
	const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	for (;;)
	{
		Job job;
		{
			std::unique_lock<std::mutex> lock(gMutex);
			gCv.wait(lock, [] { return gQuit || !gJobs.empty(); });
			if (gQuit) break;
			job = gJobs.front();
			gJobs.pop_front();
		}

		gRunningKind = (job.kind == JobSearch) ? 1 : 0;
		gRunningGeneration = job.generation;
		// 排队期间又进了新目录/又改了搜索词：这条已经作废，直接丢掉让位，
		// 别把线程花在必然被判废的结果上。
		if ((job.kind == JobScan || job.kind == JobSearch) && JobStale()) continue;

		if (job.kind == JobScan)
		{
			ScanResult* result = new ScanResult();
			result->generation = job.generation;
			result->path = job.path;
			// "驱动器"是虚拟目录：不走文件系统，也不写目录缓存。
			if (IsDrivesPath(job.path))
				result->entries = ScanDrives();
			else
				result->entries = ScanDirectory(job.path);
			if (!IsDrivesPath(job.path) && IsDirectory(job.path)) DirCacheStore(job.path, result->entries);
			HWND target = g.hwnd;
			if (target) PostMessageW(target, kMsgScan, 0, (LPARAM)result);
			else delete result;
		}
		else if (job.kind == JobSearch)
		{
			SearchResult* result = new SearchResult();
			result->generation = job.generation;
			result->path = job.path;
			result->query = job.query;
			std::wstring needle = LowerKey(job.query);
			SearchDirectoryTree(job.path, needle, std::wstring(), result->entries, 0);
			std::sort(result->entries.begin(), result->entries.end(), [](const Entry& a, const Entry& b)
			{
				if (a.isDir != b.isDir) return a.isDir;
				int cmp = StrCmpLogicalW(a.name.c_str(), b.name.c_str());
				if (cmp != 0) return cmp < 0;
				return StrCmpLogicalW(a.display.c_str(), b.display.c_str()) < 0;
			});
			HWND target = g.hwnd;
			if (target) PostMessageW(target, kMsgSearch, 0, (LPARAM)result);
			else delete result;
		}
		else
		{
			// 走到这里说明队列里混进了未知类型：丢掉了事，别静默占着线程。
			continue;
		}
	}
	DirCacheClose();
	if (SUCCEEDED(hrCo)) CoUninitialize();
}

// 缩略图任务：只问 Shell，自己不解码。
// 顺序 = 正常抽取（缓存优先）→ 系统共享 thumbcache → 文件图标兜底；
// force 时改用 IThumbnailCache + WTS_FORCEEXTRACTION，让 Shell 绕过缓存重新生成。
void HandleThumbJob(const Job& job)
{
	ThumbPayload* payload = new ThumbPayload();
	payload->size = job.size;   // 缓存按「路径+尺寸」存，Store 之前必须有值
	// 图片/视频才有"真缩略图"可言；文件夹、exe、txt 的图标就是最终结果，正常缓存。
	const bool mediaFile = (IsImageFile(job.path) || IsVideoFile(job.path)) && !IsDirectory(job.path);
	bool ok = false;
	if (job.force)
	{
		// 系统缓存里是旧预览，必须绕过缓存重新抽取。
		ok = MakeThumbForced(job.path, job.size, *payload);
		// 媒体的图标兜底不进磁盘缓存：存进去就再也换不回视频帧。
		if (ok && !(payload->iconFallback && mediaFile))
			ThumbCacheStore(job.path, job.fileSize, job.stamp, *payload);
		if (ok && !payload->iconFallback)
		{
			std::lock_guard<std::mutex> lock(gMutex);
			gForceThumb.erase(LowerKey(job.path));
		}
	}
	else
	{
		ok = ThumbCacheLoad(job.path, job.fileSize, job.stamp, job.size, *payload);
		if (!ok)
		{
			ok = MakeThumb(job.path, job.size, *payload);
			if (ok && !(payload->iconFallback && mediaFile))
				ThumbCacheStore(job.path, job.fileSize, job.stamp, *payload);
		}
	}
	payload->stamp = job.stamp;
	// 生成失败也要回一个空结果，清掉 UI 侧的 pending 标记。
	HWND target = g.hwnd;
	if (target) PostMessageW(target, kMsgThumb, 0, (LPARAM)payload);
	else delete payload;
}

void ThumbLoop()
{
	// 同 WorkerLoop：失败也继续跑，单条抽帧自己有失败分支，别在这里 return 把线程弄死。
	const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	for (;;)
	{
		Job job;
		{
			std::unique_lock<std::mutex> lock(gMutex);
			gThumbCv.wait(lock, [] { return gQuit || !gThumbJobs.empty(); });
			if (gQuit && gThumbJobs.empty()) break;
			job = gThumbJobs.front();
			gThumbJobs.pop_front();
		}
		HandleThumbJob(job);
	}
	if (SUCCEEDED(hrCo)) CoUninitialize();
}

void DimensionLoop()
{
	// 同 WorkerLoop：COM 起不来也继续，单条读取自己有失败分支。
	const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	for (;;)
	{
		Job job;
		{
			std::unique_lock<std::mutex> lock(gMutex);
			gDimensionCv.wait(lock, [] { return gQuit || !gDimensionJobs.empty(); });
			if (gQuit && gDimensionJobs.empty()) break;
			job = gDimensionJobs.front();
			gDimensionJobs.pop_front();
		}
		DimensionResult* result = new DimensionResult();
		result->path = job.path;
		ImageDimensions(job.path, result->width, result->height, &result->durationSec);
		HWND target = g.hwnd;
		if (target) PostMessageW(target, kMsgDimension, 0, (LPARAM)result);
		else delete result;
	}
	if (SUCCEEDED(hrCo)) CoUninitialize();
}

std::wstring ThumbKey(const std::wstring& path, int size)
{
	wchar_t suffix[32] = {};
	swprintf_s(suffix, L"|%d", size);
	return path + suffix;
}

// 内存表的键：小写路径 + 尺寸。Windows 路径不区分大小写，
// 这里统一成小写，免得同一个文件因为大小写不同存成两条。
std::wstring ThumbIndexKey(const std::wstring& path, int size)
{
	return ThumbKey(LowerKey(path), size);
}

// LRU 用的时间刻度，只在 UI 线程动（查表、提交都在 UI 线程）。
ULONGLONG gThumbUseTick = 0;
}

void StartWorker()
{
	if (gStarted) return;
	gQuit = false;
	gStarted = true;
	gThread = std::thread(WorkerLoop);
	gThumbThreads.clear();
	for (int i = 0; i < kThumbThreads; ++i) gThumbThreads.emplace_back(ThumbLoop);
	gDimensionThreads.clear();
	for (int i = 0; i < kDimensionThreads; ++i) gDimensionThreads.emplace_back(DimensionLoop);
}

void StopWorker()
{
	if (!gStarted) return;
	{
		std::lock_guard<std::mutex> lock(gMutex);
		gQuit = true;
	}
	gCv.notify_all();
	gThumbCv.notify_all();
	gDimensionCv.notify_all();
	if (gThread.joinable()) gThread.join();
	for (std::thread& thread : gThumbThreads)
	{
		if (thread.joinable()) thread.join();
	}
	gThumbThreads.clear();
	for (std::thread& thread : gDimensionThreads)
	{
		if (thread.joinable()) thread.join();
	}
	gDimensionThreads.clear();
	ThumbCacheClose();
	gStarted = false;
	gJobs.clear();
	gThumbJobs.clear();
	gDimensionJobs.clear();
	gPending.clear();
	gDimensionPending.clear();
	gDimensionStart.clear();
}

void RequestScan(const std::wstring& path, uint64_t generation)
{
	if (!gStarted) return;
	// 先发布再排队：正在跑的那条（哪怕是搜索）下一轮检查就能看到自己作废。
	gLiveScanGeneration.store(generation, std::memory_order_relaxed);
	Job job;
	job.kind = JobScan;
	job.path = path;
	job.generation = generation;
	{
		std::lock_guard<std::mutex> lock(gMutex);
		// 新的扫描请求会让旧请求作废，队列里只保留最新的一次。
		for (size_t i = gJobs.size(); i > 0; --i)
		{
			if (gJobs[i - 1].kind == JobScan) gJobs.erase(gJobs.begin() + (i - 1));
		}
		// 换了目录，旧目录排队等待的抽帧全部作废：否则新目录的缩略图
		// 要排在几十个旧条目后面，用户看到的又是"有的有、有的没有"。
		for (const Job& dropped : gThumbJobs) gPending.erase(ThumbKey(dropped.path, dropped.size));
		gThumbJobs.clear();
		// 失败记忆只在本视图内有效：进目录/刷新=新的一次机会。
		gFailed.clear();
		// 尺寸/时长同理：旧版这两张表从不清，取不到属性的视频会永远停在
		// "时长：读取中…"（gDimensionDone 记过就不再排队，等于把失败当成了结果）。
		gDimensionJobs.clear();
		gDimensionPending.clear();
		gDimensionDone.clear();
		gDimensionStart.clear();
		gUpgrade.clear();
		// 首帧探测也只在本视图内各试一次。
		gSyncProbeTried.clear();
		gSyncProbeCount = 0;
		gSyncProbeStop = false;
		// 放到队首：切目录/删完文件后的刷新不能被积压的任务压在后面，
		// 否则会出现"点了没反应，过一会儿才动"。
		gJobs.push_front(job);
	}
	gCv.notify_one();
}

void RequestSearch(const std::wstring& path, const std::wstring& query, uint64_t generation)
{
	if (!gStarted) return;
	// 同上：新的搜索词一进来，正在跑的旧搜索立刻作废。
	gLiveSearchGeneration.store(generation, std::memory_order_relaxed);
	Job job;
	job.kind = JobSearch;
	job.path = path;
	job.query = query;
	job.generation = generation;
	{
		std::lock_guard<std::mutex> lock(gMutex);
		for (size_t i = gJobs.size(); i > 0; --i)
		{
			if (gJobs[i - 1].kind == JobSearch) gJobs.erase(gJobs.begin() + (i - 1));
		}
		gJobs.push_front(job);
	}
	gCv.notify_one();
}

void RequestThumb(const std::wstring& path, int size, uint64_t fileSize, uint64_t stamp)
{
	if (!gStarted) return;
	std::wstring key = ThumbKey(path, size);
	if (gPending.find(key) != gPending.end()) return;
	gPending.insert(key);

	Job job;
	job.kind = JobThumb;
	job.path = path;
	job.size = size;
	job.fileSize = fileSize;
	job.stamp = stamp;
	// 渲染失败一次就记进本视图的黑名单，不再自己重试：Shell 抽不出来就是抽不出来，
	// 下次进目录或刷新时会重新抽（Explorer++ 同样只给一次机会）。
	job.force = gForceThumb.find(LowerKey(path)) != gForceThumb.end();
	{
		std::lock_guard<std::mutex> lock(gMutex);
		gThumbJobs.push_back(job);
	}
	gThumbCv.notify_one();
}

void RequestDimension(const std::wstring& path)
{
	if (!gStarted || path.empty()) return;
	std::wstring key = LowerKey(path);
	if (gDimensionPending.find(key) != gDimensionPending.end()) return;
	if (gDimensionDone.find(key) != gDimensionDone.end()) return;
	gDimensionPending.insert(key);
	gDimensionStart[key] = GetTickCount64();

	Job job;
	job.kind = JobDimension;
	job.path = path;
	{
		std::lock_guard<std::mutex> lock(gMutex);
		gDimensionJobs.push_back(job);
	}
	gDimensionCv.notify_one();
}

bool DimensionPending(const std::wstring& path)
{
	return gDimensionPending.find(LowerKey(path)) != gDimensionPending.end();
}

// 排队中且没超时才算"读取中"：被占用/加锁的视频会让属性处理器卡住，
// 一直显示"读取中…"就是把卡住说成了正在读。
bool DimensionReading(const std::wstring& path)
{
	std::wstring key = LowerKey(path);
	if (gDimensionPending.find(key) == gDimensionPending.end()) return false;
	auto it = gDimensionStart.find(key);
	if (it == gDimensionStart.end()) return true;
	return GetTickCount64() - it->second < kDimensionReadTimeoutMs;
}

bool ThumbPending(const std::wstring& path, int size)
{
	std::wstring key = ThumbKey(path, size);
	return gPending.find(key) != gPending.end();
}

int ThumbPendingCount()
{
	return (int)gPending.size();
}

bool ThumbFailed(const std::wstring& path, int size)
{
	std::wstring key = ThumbKey(path, size);
	auto it = gFailed.find(key);
	return it != gFailed.end() && it->second >= kThumbFailLimit;
}

// 手上那张图是不是明显小于目标尺寸（例如系统缓存里只有 96 的旧图，却被请求成 144）。
// 这种图能显示，但必须顺带补一次正确尺寸的抽取，否则永远是小图。
bool ThumbUndersized(const Thumb& thumb, int size)
{
	int width = thumb.contentW > 0 ? thumb.contentW : 0;
	int height = thumb.contentH > 0 ? thumb.contentH : 0;
	if (width <= 0 || height <= 0 || size <= 0) return false;
	int longest = width > height ? width : height;
	return longest * 4 < size * 3;
}

bool ThumbUpgradeTried(const std::wstring& path, int size)
{
	return gUpgrade.find(ThumbKey(path, size)) != gUpgrade.end();
}

void MarkThumbUpgradeTried(const std::wstring& path, int size)
{
	gUpgrade.insert(ThumbKey(path, size));
}

// stamp != 0：只认时间戳一致的缩略图，用于判断「是否还需要重新取图」。
Thumb* FindThumb(const std::wstring& path, int size, uint64_t stamp)
{
	auto it = g.thumbIndex.find(ThumbIndexKey(path, size));
	if (it == g.thumbIndex.end() || it->second >= g.thumbs.size()) return nullptr;
	Thumb& thumb = g.thumbs[it->second];
	if (stamp && thumb.stamp != stamp) return nullptr;
	thumb.used = ++gThumbUseTick;
	return &thumb;
}

// 绘制用：不管时间戳，先拿手上已有的那张。新图到达前继续显示旧预览，
// 避免超大图标下一次刷新时先闪一个 32px 回退图标。
Thumb* FindThumbAny(const std::wstring& path, int size)
{
	auto it = g.thumbIndex.find(ThumbIndexKey(path, size));
	if (it == g.thumbIndex.end() || it->second >= g.thumbs.size()) return nullptr;
	Thumb& thumb = g.thumbs[it->second];
	thumb.used = ++gThumbUseTick;
	return &thumb;
}

void InvalidateThumbForPath(const std::wstring& path)
{
	if (path.empty()) return;
	// 只删磁盘缓存；内存里那张旧图留着继续显示，直到新预览回来替换。
	ThumbCacheInvalidate(path);

	std::wstring prefix = path + L"|";
	for (auto it = gFailed.begin(); it != gFailed.end();)
	{
		if (_wcsnicmp(it->first.c_str(), prefix.c_str(), prefix.size()) == 0) it = gFailed.erase(it);
		else ++it;
	}
	// 文件变了，之前问到的尺寸/时长作废，下次重绘重新排队。
	gDimensionDone.erase(LowerKey(path));
}

void ApplyChildThumbChanges(const std::vector<std::wstring>& paths)
{
	if (paths.empty()) return;

	for (const std::wstring& path : paths)
	{
		WIN32_FILE_ATTRIBUTE_DATA info{};
		if (!GetFileAttributesExW(ApiPath(path).c_str(), GetFileExInfoStandard, &info)) continue;
		uint64_t size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;

		// 通知 Shell 该条目已变，让系统的 thumbcache 丢掉旧预览；
		// 否则重新调用 IShellItemImageFactory 仍会拿回同一张旧图。
		SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT,
			path.c_str(), nullptr);
		auto apply = [&](std::vector<Entry>& list)
		{
			for (Entry& entry : list)
			{
				if (_wcsicmp(entry.path.c_str(), path.c_str()) != 0) continue;
				if (!entry.isDir) entry.size = size;
				entry.mtime = info.ftLastWriteTime;
				entry.imageW = -1;
				entry.imageH = -1;
				entry.durationSec = -1;
			}
		};
		apply(g.entries);
		apply(g.directoryEntries);
		InvalidateThumbForPath(path);
		{
			// 下一次取这张图时强制绕过系统缓存重新抽取。
			std::lock_guard<std::mutex> lock(gMutex);
			if (gForceThumb.size() > 256) gForceThumb.clear();
			gForceThumb.insert(LowerKey(path));
		}
	}

	if (g.hwnd)
	{
		RECT list = ListRect();
		InvalidateClientRect(&list);
	}
	RequestVisibleThumbs();
}

void RenameThumbPathsInMemory(const std::wstring& oldPath, const std::wstring& newPath, bool directory)
{
	if (oldPath.empty() || newPath.empty() || oldPath == newPath) return;
	std::wstring prefix = oldPath;
	if (directory && !prefix.empty() && prefix.back() != L'\\') prefix.push_back(L'\\');

	for (Thumb& thumb : g.thumbs)
	{
		if (_wcsicmp(thumb.path.c_str(), oldPath.c_str()) == 0)
		{
			thumb.path = newPath;
		}
		else if (directory && _wcsnicmp(thumb.path.c_str(), prefix.c_str(), prefix.size()) == 0)
		{
			thumb.path = newPath + thumb.path.substr(oldPath.size());
		}
	}
	// 路径变了，索引也得跟着重建（表里存的是下标，不是键）。
	// 改名可能撞上已经存在的"路径|尺寸"（例如把 a.jpg 改成 b.jpg，而 b.jpg 的图在表里）：
	// 直接覆盖索引会留下一条谁也查不到的孤儿，索引条数就和表脱节了——
	// 这里按"同一键只留一条，留最近用过的"合并，另一条连位图一起丢掉。
	std::vector<Thumb> merged;
	merged.reserve(g.thumbs.size());
	g.thumbIndex.clear();
	for (Thumb& thumb : g.thumbs)
	{
		std::wstring key = ThumbIndexKey(thumb.path, thumb.size);
		auto it = g.thumbIndex.find(key);
		if (it == g.thumbIndex.end())
		{
			g.thumbIndex[key] = merged.size();
			merged.push_back(thumb);
			continue;
		}
		Thumb& keep = merged[it->second];
		if (thumb.used >= keep.used)
		{
			if (keep.bitmap) DeleteObject(keep.bitmap);
			keep = thumb;
		}
		else if (thumb.bitmap)
		{
			DeleteObject(thumb.bitmap);
		}
	}
	g.thumbs = std::move(merged);
}

void ClearThumbs()
{
	for (Thumb& thumb : g.thumbs)
	{
		if (thumb.bitmap) DeleteObject(thumb.bitmap);
	}
	g.thumbs.clear();
	g.thumbIndex.clear();
	gPending.clear();
	gFailed.clear();
}

void HandleDimensionMessage(LPARAM lParam)
{
	DimensionResult* result = (DimensionResult*)lParam;
	if (!result) return;

	gDimensionPending.erase(LowerKey(result->path));
	gDimensionStart.erase(LowerKey(result->path));
	if (gDimensionDone.size() > 4096) gDimensionDone.clear();
	gDimensionDone.insert(LowerKey(result->path));

	int visibleIndex = -1;
	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (_wcsicmp(g.entries[i].path.c_str(), result->path.c_str()) != 0) continue;
		g.entries[i].imageW = result->width;
		g.entries[i].imageH = result->height;
		g.entries[i].durationSec = result->durationSec;
		if (visibleIndex < 0) visibleIndex = VisibleAt(i);
	}

	if (g.hwnd && visibleIndex >= 0)
	{
		RECT item = ItemRect(visibleIndex);
		InvalidateClientRect(&item);
	}
	HoverTipDimensionReady(result->path);
	delete result;
}

// 把一帧缩略图放进内存表；同路径同尺寸已有旧图就地替换，避免画面上新旧交替。
static void CommitThumbPayload(const ThumbPayload& payload)
{
	if (payload.width <= 0 || payload.height <= 0 || payload.pixels.empty()) return;

	if (g.thumbIndex.size() >= 320)
	{
		// 淘汰最久没被画过的那一张（LRU）。swap-erase 保持 O(1)，索引补改一行。
		size_t victim = 0;
		for (size_t i = 1; i < g.thumbs.size(); ++i)
		{
			if (g.thumbs[i].used < g.thumbs[victim].used) victim = i;
		}
		g.thumbIndex.erase(ThumbIndexKey(g.thumbs[victim].path, g.thumbs[victim].size));
		if (g.thumbs[victim].bitmap) DeleteObject(g.thumbs[victim].bitmap);
		if (victim != g.thumbs.size() - 1)
		{
			g.thumbs[victim] = g.thumbs.back();
			g.thumbIndex[ThumbIndexKey(g.thumbs[victim].path, g.thumbs[victim].size)] = victim;
		}
		g.thumbs.pop_back();
	}

	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = payload.width;
	info.bmiHeader.biHeight = -payload.height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;

	void* bits = nullptr;
	HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!bitmap || !bits)
	{
		if (bitmap) DeleteObject(bitmap);
		return;
	}
	memcpy(bits, payload.pixels.data(), payload.pixels.size() * sizeof(uint32_t));

	auto found = g.thumbIndex.find(ThumbIndexKey(payload.path, payload.size));
	Thumb* existing = found == g.thumbIndex.end() ? nullptr : &g.thumbs[found->second];
	if (!existing)
	{
		Thumb thumb;
		thumb.path = payload.path;
		thumb.size = payload.size;
		g.thumbs.push_back(thumb);
		g.thumbIndex[ThumbIndexKey(thumb.path, thumb.size)] = g.thumbs.size() - 1;
		existing = &g.thumbs.back();
	}
	else if (existing->bitmap)
	{
		DeleteObject(existing->bitmap);
	}
	existing->used = ++gThumbUseTick;
	existing->bitmap = bitmap;
	existing->stamp = payload.stamp;
	existing->iconFallback = payload.iconFallback;
	existing->contentX = payload.contentX;
	existing->contentY = payload.contentY;
	existing->contentW = payload.contentW;
	existing->contentH = payload.contentH;
}

// 首帧同步探测：在 WM_PAINT 里调用，只读系统缓存（WTS_INCACHEONLY），不触发抽取。
// 命中就直接上屏真图，不先闪图标；每条目每视图只试一次，整体有次数和耗时上限。
bool SyncCachedThumb(const std::wstring& path, int size, uint64_t stamp)
{
	if (gSyncProbeStop || path.empty()) return false;
	if (FindThumbAny(path, size)) return true;

	std::wstring key = ThumbKey(path, size);
	if (gSyncProbeTried.find(key) != gSyncProbeTried.end()) return false;
	if (gSyncProbeCount >= kSyncProbeLimit)
	{
		gSyncProbeStop = true;
		return false;
	}
	++gSyncProbeCount;
	gSyncProbeTried.insert(key);

	ULONGLONG start = GetTickCount64();
	ThumbPayload payload;
	payload.path = path;
	payload.size = size;
	payload.stamp = stamp;
	bool hit = MakeThumbCachedOnly(path, size, payload) && !payload.iconFallback;
	if (hit) CommitThumbPayload(payload);
	if (GetTickCount64() - start > kSyncProbeBudgetMs) gSyncProbeStop = true;
	return hit;
}

void HandleThumbMessage(LPARAM lParam)
{
	ThumbPayload* payload = (ThumbPayload*)lParam;
	if (!payload) return;

	std::wstring key = ThumbKey(payload->path, payload->size);
	gPending.erase(key);

	int entryIndex = -1;
	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (_wcsicmp(g.entries[i].path.c_str(), payload->path.c_str()) == 0)
		{
			entryIndex = i;
			break;
		}
	}
	int visibleIndex = entryIndex >= 0 ? VisibleAt(entryIndex) : -1;
	// 按路径判定是不是媒体，不依赖当前列表：结果回来时用户可能已经换了目录。
	bool media = IsImageFile(payload->path) || IsVideoFile(payload->path);

	if (payload->width > 0 && payload->height > 0 && !payload->pixels.empty())
	{
		if (payload->iconFallback && media)
		{
			// 媒体文件只拿到文件图标：图标由 DrawShellIcon 负责，这里**不提交**成缩略图。
			// 提交了 FindThumb 就会命中，"这张图够大、不用再抽"——结果是永远停在图标，
			// 装好缩略图扩展也长不出来（.webp 这类就卡在这条路上）。
			// 只记一次失败，下一次重绘/换视图再抽；连续失败到上限才真正封死。
			++gFailed[key];
		}
		else
		{
			CommitThumbPayload(*payload);
		}
	}
	else
	{
		++gFailed[key];
	}

	delete payload;
	if (g.hwnd && visibleIndex >= 0)
	{
		// 缩略图到达只刷新对应条目，不再整窗重绘。
		RECT item = ItemRect(visibleIndex);
		InvalidateClientRect(&item);
	}
	RequestVisibleThumbs();
}
