#include "filesystem/filesystem.h"
#include "core/model.h"
#include "ui/ui.h"
#include "app/app.h"
#include "platform/platform.h"

#include <sqlite3.h>
#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// 文件夹体积：后台统计 + 持久化缓存。
//
// 不再给统计设 8 秒上限。上限本身只换来一句"超过 8 秒未统计完"的废话，
// 统计跑在独立线程上、不占 UI 线程，跑多久都不伤界面；真正要防的是
// "鼠标已经移开还在白算"，那由 generation 取代机制解决（新请求进来，旧遍历在下一个检查点放弃）。
//
// 缓存一条记录 = 一个目录的递归体积：
//   stamp 取该目录自身的「最后修改时间」(FILETIME)。
//   NTFS 在目录下增/删/改名时会刷新这个时间，所以它是"这一层条目变了"的可靠失效信号；
//   深层某个文件变大不会刷新上层目录，属于已知误差（比要求它每次悬停都全树重扫划算得多）。
//
// 一次遍历顺手把所有子目录的小计一起收进缓存（WinDirStat 的做法：一趟遍历喂饱一整片子树），
// 所以悬停过一次 C:\Windows 之后，它下面的子目录基本都能秒出。
//
// 持久化：FileExplorer.data\cache\sizes.db，和 directories.db 同一个目录。
// 统计线程启动时整表预热进内存（最多 20000 条），之后悬停只查内存，不碰磁盘。
// 悬停命中缓存 → 立刻显示旧值；同时后台只做 1 次 GetFileAttributesExW 校验 stamp，
// 变了才重新遍历，结果回来原地替换文本（所以不会出现先闪一下"计算中"）。

namespace
{
constexpr size_t kMaxEntries = 20000;      // 内存/磁盘保留的上限
constexpr size_t kMaxWalkResults = 4000;   // 单次遍历最多回写多少个子目录小计
constexpr int kMaxDepth = 96;              // 递归深度上限（防病态目录树）
constexpr int kPruneEvery = 32;            // 每 N 次批量写裁剪一次

struct SizeEntry
{
	uint64_t size = 0;
	uint64_t stamp = 0;
	ULONGLONG touched = 0;   // 仅内存用：上次回写"最近使用"的 tick
};

std::thread gThread;
std::mutex gMutex;
std::condition_variable gCv;
std::wstring gWant;
uint64_t gWantGen = 0;
uint64_t gDoneGen = 0;
bool gQuit = false;
bool gStarted = false;
std::wstring gWalking;                     // 正在遍历的路径（空 = 空闲）
std::unordered_map<std::wstring, SizeEntry> gCache;

// sqlite 句柄只由统计线程碰，所以不加锁。
sqlite3* gDb = nullptr;
bool gDbTried = false;
int gBatchCount = 0;

std::wstring KeyOf(const std::wstring& path)
{
	std::wstring key = path;
	for (wchar_t& ch : key) ch = (wchar_t)towlower(ch);
	return key;
}

std::string Utf8(const std::wstring& text)
{
	if (text.empty()) return std::string();
	int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(),
		nullptr, 0, nullptr, nullptr);
	if (length <= 0) return std::string();
	std::string result((size_t)length, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(),
		&result[0], length, nullptr, nullptr);
	return result;
}

std::wstring FromUtf8(const char* text, int length)
{
	if (!text || length <= 0) return std::wstring();
	int chars = MultiByteToWideChar(CP_UTF8, 0, text, length, nullptr, 0);
	if (chars <= 0) return std::wstring();
	std::wstring result((size_t)chars, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text, length, &result[0], chars);
	return result;
}

uint64_t FileTimeValue(const FILETIME& ft)
{
	return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

sqlite3_int64 NowMs()
{
	FILETIME now{};
	GetSystemTimeAsFileTime(&now);
	return (sqlite3_int64)(FileTimeValue(now) / 10000ULL);
}

// 目录自身的修改时间：拿不到（不存在/无权限/网络盘掉线）就返回 false。
bool DirStamp(const std::wstring& path, uint64_t& stamp)
{
	stamp = 0;
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (!GetFileAttributesExW(ApiPath(path).c_str(), GetFileExInfoStandard, &data)) return false;
	stamp = FileTimeValue(data.ftLastWriteTime);
	return true;
}

bool DbOpen()
{
	if (gDb) return true;
	if (gDbTried) return false;
	gDbTried = true;

	CreateDirectoryW(DataDirectory().c_str(), nullptr);
	CreateDirectoryW(CacheDirectory().c_str(), nullptr);
	std::string file = Utf8(CacheDirectory() + L"\\sizes.db");
	if (sqlite3_open_v2(file.c_str(), &gDb,
		SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK)
	{
		if (gDb) sqlite3_close(gDb);
		gDb = nullptr;
		return false;
	}
	sqlite3_busy_timeout(gDb, 3000);
	sqlite3_exec(gDb, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
	sqlite3_exec(gDb, "PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);
	const char* schema =
		"CREATE TABLE IF NOT EXISTS FolderSizes ("
		" path TEXT COLLATE NOCASE PRIMARY KEY,"
		" size INTEGER NOT NULL,"
		" stamp INTEGER NOT NULL,"
		" updated INTEGER NOT NULL);";
	if (sqlite3_exec(gDb, schema, nullptr, nullptr, nullptr) != SQLITE_OK)
	{
		sqlite3_close(gDb);
		gDb = nullptr;
		return false;
	}
	return true;
}

// 启动预热：整表读进内存。先读到局部表再拿锁，避免 UI 线程查缓存时被这一趟挡住。
void LoadAll()
{
	if (!DbOpen()) return;
	sqlite3_stmt* statement = nullptr;
	if (sqlite3_prepare_v2(gDb,
		"SELECT path,size,stamp FROM FolderSizes ORDER BY updated DESC LIMIT ?1;",
		-1, &statement, nullptr) != SQLITE_OK) return;
	sqlite3_bind_int64(statement, 1, (sqlite3_int64)kMaxEntries);

	std::vector<std::pair<std::wstring, SizeEntry>> loaded;
	loaded.reserve(1024);
	while (sqlite3_step(statement) == SQLITE_ROW)
	{
		const char* text = (const char*)sqlite3_column_text(statement, 0);
		int bytes = sqlite3_column_bytes(statement, 0);
		std::wstring path = FromUtf8(text, bytes);
		if (path.empty()) continue;
		SizeEntry entry;
		entry.size = (uint64_t)sqlite3_column_int64(statement, 1);
		entry.stamp = (uint64_t)sqlite3_column_int64(statement, 2);
		loaded.emplace_back(std::move(path), entry);
	}
	sqlite3_finalize(statement);
	if (loaded.empty()) return;

	std::lock_guard<std::mutex> lock(gMutex);
	for (auto& row : loaded)
	{
		auto& slot = gCache[KeyOf(row.first)];
		if (slot.stamp == 0 && slot.size == 0) slot = row.second;
	}
}

void PruneLocked()
{
	if (!gDb) return;
	const char* sql =
		"DELETE FROM FolderSizes WHERE path NOT IN "
		"(SELECT path FROM FolderSizes ORDER BY updated DESC LIMIT 20000);";
	sqlite3_exec(gDb, sql, nullptr, nullptr, nullptr);
	sqlite3_exec(gDb, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr);
}

// 一批结果一次事务写盘；单条失败不影响别的。
void StoreBatch(const std::vector<std::pair<std::wstring, SizeEntry>>& rows)
{
	if (rows.empty() || !DbOpen()) return;
	if (sqlite3_exec(gDb, "BEGIN;", nullptr, nullptr, nullptr) != SQLITE_OK) return;

	sqlite3_stmt* statement = nullptr;
	if (sqlite3_prepare_v2(gDb,
		"INSERT OR REPLACE INTO FolderSizes (path,size,stamp,updated) VALUES (?1,?2,?3,?4);",
		-1, &statement, nullptr) == SQLITE_OK)
	{
		sqlite3_int64 now = NowMs();
		for (const auto& row : rows)
		{
			std::string key = Utf8(row.first);
			if (key.empty()) continue;
			sqlite3_bind_text(statement, 1, key.c_str(), (int)key.size(), SQLITE_TRANSIENT);
			sqlite3_bind_int64(statement, 2, (sqlite3_int64)row.second.size);
			sqlite3_bind_int64(statement, 3, (sqlite3_int64)row.second.stamp);
			sqlite3_bind_int64(statement, 4, now);
			sqlite3_step(statement);
			sqlite3_reset(statement);
		}
		sqlite3_finalize(statement);
	}
	sqlite3_exec(gDb, "COMMIT;", nullptr, nullptr, nullptr);

	if (++gBatchCount % kPruneEvery == 0) PruneLocked();
}

// 只刷新"最近使用"，让裁剪时留住常用目录。
void TouchRow(const std::wstring& path)
{
	if (!DbOpen()) return;
	sqlite3_stmt* statement = nullptr;
	if (sqlite3_prepare_v2(gDb, "UPDATE FolderSizes SET updated=?1 WHERE path=?2;",
		-1, &statement, nullptr) != SQLITE_OK) return;
	std::string key = Utf8(path);
	sqlite3_bind_int64(statement, 1, NowMs());
	sqlite3_bind_text(statement, 2, key.c_str(), (int)key.size(), SQLITE_TRANSIENT);
	sqlite3_step(statement);
	sqlite3_finalize(statement);
}

void PostResult(const std::wstring& path, uint64_t size, bool partial = false)
{
	FolderSizeResult* result = new FolderSizeResult();
	result->path = path;
	result->size = size;
	result->partial = partial;
	HWND target = g.hwnd;
	if (target) PostMessageW(target, kMsgFolderSize, 0, (LPARAM)result);
	else delete result;
}

struct WalkState
{
	std::wstring path;
	uint64_t generation = 0;
	int visited = 0;
	bool superseded = false;
	// 遍历途中已经累加到的文件总量：单调递增，所以它是最终值的下界，随时可以说出口。
	uint64_t partial = 0;
	uint64_t posted = 0;
	ULONGLONG lastPost = 0;
	std::vector<std::pair<std::wstring, SizeEntry>> results;
};

// 大目录要跑几十秒，别让提示框一直停在"计算中"：每 400ms 把当前下界推一次。
void ProgressTick(WalkState& state)
{
	if (state.partial == state.posted) return;
	ULONGLONG now = GetTickCount64();
	if (state.lastPost != 0 && now - state.lastPost < 400) return;
	state.lastPost = now;
	state.posted = state.partial;
	PostResult(state.path, state.partial, true);
}

// 每 64 个目录看一次"我还要不要继续"，顺便把下界推给提示框。
bool AbortCheck(WalkState& state)
{
	if (state.superseded) return true;
	if ((++state.visited & 63) != 0) return false;
	ProgressTick(state);
	std::lock_guard<std::mutex> lock(gMutex);
	if (gQuit || state.generation != gWantGen) state.superseded = true;
	return state.superseded;
}

// 递归累加。返回 false = 被取代，调用方要把整棵子树立刻丢掉。
bool SumDir(WalkState& state, const std::wstring& dir, uint64_t stamp, int depth, uint64_t& total)
{
	total = 0;
	if (depth > kMaxDepth) return true;

	std::wstring pattern = dir;
	if (!pattern.empty() && pattern.back() != L'\\') pattern.push_back(L'\\');
	pattern += L'*';
	pattern = ApiPath(pattern);

	WIN32_FIND_DATAW data{};
	HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
		FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (find != INVALID_HANDLE_VALUE)
	{
		do
		{
			if (data.cFileName[0] == L'.' &&
				(data.cFileName[1] == 0 || (data.cFileName[1] == L'.' && data.cFileName[2] == 0)))
				continue;
			// 不动联接点/符号链接：既会重复计数，也可能成环。
			if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

			if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			{
				if (AbortCheck(state))
				{
					FindClose(find);
					return false;
				}
				std::wstring childPath = JoinPath(dir, data.cFileName);
				uint64_t childStamp = FileTimeValue(data.ftLastWriteTime);
				uint64_t childTotal = 0;
				if (!SumDir(state, childPath, childStamp, depth + 1, childTotal))
				{
					FindClose(find);
					return false;
				}
				total += childTotal;
				// 顺手把这个子目录的小计一起留下：下次悬停它就不用再扫。
				if (state.results.size() < kMaxWalkResults)
					state.results.emplace_back(childPath, SizeEntry{ childTotal, childStamp });
			}
			else
			{
				uint64_t fileSize = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
				total += fileSize;
				state.partial += fileSize;
				if ((++state.visited & 127) == 0)
				{
					if (AbortCheck(state))
					{
						FindClose(find);
						return false;
					}
					ProgressTick(state);
				}
			}
		} while (FindNextFileW(find, &data));
		FindClose(find);
	}
	return true;
}

void Loop()
{
	LoadAll();

	for (;;)
	{
		std::wstring path;
		uint64_t generation = 0;
		{
			std::unique_lock<std::mutex> lock(gMutex);
			gCv.wait(lock, [] { return gQuit || (!gWant.empty() && gWantGen != gDoneGen); });
			if (gQuit) break;
			path = gWant;
			generation = gWantGen;
			gWalking = path;
		}

		uint64_t stamp = 0;
		bool stampOk = DirStamp(path, stamp);

		bool cached = false;
		uint64_t cachedSize = 0;
		uint64_t cachedStamp = 0;
		{
			std::lock_guard<std::mutex> lock(gMutex);
			auto it = gCache.find(KeyOf(path));
			if (it != gCache.end())
			{
				cached = true;
				cachedSize = it->second.size;
				cachedStamp = it->second.stamp;
			}
		}

		// 缓存还新鲜：一次系统调用就交差，不遍历磁盘。
		if (cached && stampOk && cachedStamp == stamp)
		{
			// "最近使用"最多每 5 分钟回写一次，避免每次悬停都写一行库。
			bool touch = false;
			{
				std::lock_guard<std::mutex> lock(gMutex);
				auto it = gCache.find(KeyOf(path));
				if (it != gCache.end())
				{
					ULONGLONG now = GetTickCount64();
					if (it->second.touched == 0 || now - it->second.touched > 300000)
					{
						it->second.touched = now;
						touch = true;
					}
				}
				if (gDoneGen < generation) gDoneGen = generation;
				gWalking.clear();
			}
			if (touch) TouchRow(path);
			PostResult(path, cachedSize);
			continue;
		}

		// 路径此刻不可访问（网络盘掉线/权限）：保留旧值，别把缓存清成未知。
		if (cached && !stampOk)
		{
			{
				std::lock_guard<std::mutex> lock(gMutex);
				if (gDoneGen < generation) gDoneGen = generation;
				gWalking.clear();
			}
			PostResult(path, cachedSize);
			continue;
		}

		WalkState state;
		state.path = path;
		state.generation = generation;
		state.lastPost = GetTickCount64();
		uint64_t total = 0;
		bool ok = SumDir(state, path, stamp, 0, total);

		bool superseded = false;
		{
			std::lock_guard<std::mutex> lock(gMutex);
			if (state.superseded || ok == false || generation != gWantGen) superseded = true;
			if (gDoneGen < generation) gDoneGen = generation;
			gWalking.clear();
			if (!superseded)
			{
				if (gCache.size() > kMaxEntries * 3) gCache.clear();
				gCache[KeyOf(path)] = SizeEntry{ total, stamp };
				for (const auto& row : state.results)
					gCache[KeyOf(row.first)] = row.second;
			}
		}
		if (superseded) continue;

		state.results.emplace_back(path, SizeEntry{ total, stamp });
		StoreBatch(state.results);
		PostResult(path, total);
	}
}
}

void StartFolderSizeCache()
{
	if (gStarted) return;
	gStarted = true;
	gThread = std::thread(Loop);
}

void RequestFolderSize(const std::wstring& path)
{
	if (path.empty()) return;
	StartFolderSizeCache();
	{
		std::lock_guard<std::mutex> lock(gMutex);
		// 同一个目录正在遍历就别打断它，否则大目录永远算不完。
		if (!gWalking.empty() && KeyOf(gWalking) == KeyOf(path)) return;
		gWant = path;
		++gWantGen;
	}
	gCv.notify_one();
}

bool FolderSizeCached(const std::wstring& path, uint64_t& size)
{
	std::lock_guard<std::mutex> lock(gMutex);
	auto it = gCache.find(KeyOf(path));
	if (it == gCache.end()) return false;
	size = it->second.size;
	return true;
}

void HandleFolderSizeMessage(LPARAM lParam)
{
	FolderSizeResult* result = (FolderSizeResult*)lParam;
	if (!result) return;
	std::wstring path = result->path;
	uint64_t size = result->size;
	bool partial = result->partial;
	delete result;
	HoverTipFolderSizeReady(path, size, partial);
}
