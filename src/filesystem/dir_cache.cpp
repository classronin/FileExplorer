#include "filesystem/filesystem.h"
#include "platform/platform.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace
{
constexpr uint32_t kDirCacheMagic = 0x53444546u; // FEDS
constexpr uint32_t kDirCacheVersion = 2u;   // 2: 每条多一个 link 标志
constexpr size_t kMaxEntries = 200000;
constexpr size_t kMaxNameChars = 32768;
constexpr size_t kMaxBlobBytes = 64u * 1024u * 1024u;

std::mutex gDirDbMutex;
sqlite3* gDirDb = nullptr;
std::wstring gDirDbPath;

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

sqlite3_int64 DirNowMs()
{
	using namespace std::chrono;
	return (sqlite3_int64)duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool ExecLocked(const char* sql)
{
	if (!gDirDb || !sql) return false;
	char* error = nullptr;
	int rc = sqlite3_exec(gDirDb, sql, nullptr, nullptr, &error);
	if (error) sqlite3_free(error);
	return rc == SQLITE_OK;
}

bool PrepareLocked(const char* sql, sqlite3_stmt** statement)
{
	*statement = nullptr;
	if (!gDirDb || !sql) return false;
	return sqlite3_prepare_v2(gDirDb, sql, -1, statement, nullptr) == SQLITE_OK;
}

// 语句必然释放，任何提前 return 都不会漏。
struct StatementGuard
{
	sqlite3_stmt* statement = nullptr;
	~StatementGuard() { if (statement) sqlite3_finalize(statement); }
	sqlite3_stmt*& ref() { return statement; }
	operator sqlite3_stmt*() const { return statement; }
};

void BindText(sqlite3_stmt* statement, int index, const std::string& value)
{
	sqlite3_bind_text(statement, index, value.c_str(), (int)value.size(), SQLITE_TRANSIENT);
}

bool OpenLocked()
{
	if (gDirDb) return true;

	CreateDirectoryW(DataDirectory().c_str(), nullptr);
	CreateDirectoryW(CacheDirectory().c_str(), nullptr);
	gDirDbPath = CacheDirectory() + L"\\directories.db";
	std::string file = Utf8(gDirDbPath);
	int rc = sqlite3_open_v2(file.c_str(), &gDirDb,
		SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
	if (rc != SQLITE_OK)
	{
		if (gDirDb) sqlite3_close(gDirDb);
		gDirDb = nullptr;
		return false;
	}

	sqlite3_busy_timeout(gDirDb, 3000);
	ExecLocked("PRAGMA journal_mode=WAL;");
	ExecLocked("PRAGMA synchronous=NORMAL;");
	const char* schema =
		"CREATE TABLE IF NOT EXISTS DirectorySnapshots ("
		" path TEXT COLLATE NOCASE PRIMARY KEY,"
		" updated INTEGER NOT NULL,"
		" entries BLOB NOT NULL);"
		// 裁剪要按 updated 找"最老的一条"，没有索引就只能每次全表排序：
		// SQLite 官方 Query Planning 文档写明"没有合适索引时 ORDER BY 必须单独排一遍，
		// 代价 K·logK，且整份输出先进临时存储"（sqlite.org/queryplanner.html）。
		// 加了这个索引，裁剪变成沿索引走到底，不再建临时 B 树。
		"CREATE INDEX IF NOT EXISTS DirectorySnapshotsUpdated"
		" ON DirectorySnapshots(updated);"
		"CREATE TABLE IF NOT EXISTS DirectoryViews ("
		" path TEXT COLLATE NOCASE PRIMARY KEY,"
		" mode INTEGER NOT NULL,"
		" updated INTEGER NOT NULL);"
		// 搜索结果不再落盘：Explorer++ 的搜索对话框、Notepad++ 的查找，都只持久化
		// "输入过的词"，从不持久化结果（见 交互修复记录 第 80 条）。旧版本留下的
		// 表在这里删掉，别让它以"看似有用"的样子继续存在。
		"DROP TABLE IF EXISTS SearchSnapshots;"
		"PRAGMA user_version=1;";
	if (!ExecLocked(schema))
	{
		sqlite3_close(gDirDb);
		gDirDb = nullptr;
		return false;
	}
	return true;
}

void PutU32(std::vector<uint8_t>& out, uint32_t value)
{
	size_t offset = out.size();
	out.resize(offset + sizeof(value));
	memcpy(out.data() + offset, &value, sizeof(value));
}

void PutU64(std::vector<uint8_t>& out, uint64_t value)
{
	size_t offset = out.size();
	out.resize(offset + sizeof(value));
	memcpy(out.data() + offset, &value, sizeof(value));
}

void PutI32(std::vector<uint8_t>& out, int value)
{
	PutU32(out, (uint32_t)value);
}

bool GetU32(const std::vector<uint8_t>& data, size_t& offset, uint32_t& value)
{
	if (offset + sizeof(value) > data.size()) return false;
	memcpy(&value, data.data() + offset, sizeof(value));
	offset += sizeof(value);
	return true;
}

bool GetU64(const std::vector<uint8_t>& data, size_t& offset, uint64_t& value)
{
	if (offset + sizeof(value) > data.size()) return false;
	memcpy(&value, data.data() + offset, sizeof(value));
	offset += sizeof(value);
	return true;
}

bool GetI32(const std::vector<uint8_t>& data, size_t& offset, int& value)
{
	uint32_t raw = 0;
	if (!GetU32(data, offset, raw)) return false;
	value = (int)raw;
	return true;
}

uint64_t FileTimeValue(const FILETIME& ft)
{
	return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

FILETIME MakeFileTime(uint64_t value)
{
	FILETIME ft{};
	ft.dwLowDateTime = (DWORD)(value & 0xFFFFFFFFu);
	ft.dwHighDateTime = (DWORD)(value >> 32);
	return ft;
}

std::vector<uint8_t> Encode(const std::vector<Entry>& entries)
{
	std::vector<uint8_t> out;
	out.reserve(16 + entries.size() * 32);
	PutU32(out, kDirCacheMagic);
	PutU32(out, kDirCacheVersion);
	PutU32(out, (uint32_t)entries.size());
	for (const Entry& entry : entries)
	{
		size_t nameBytes = entry.name.size() * sizeof(wchar_t);
		PutU32(out, (uint32_t)entry.name.size());
		size_t offset = out.size();
		out.resize(offset + nameBytes);
		if (nameBytes) memcpy(out.data() + offset, entry.name.data(), nameBytes);
		out.push_back(entry.isDir ? 1 : 0);
		out.push_back(entry.link ? 1 : 0);
		out.push_back(0);
		out.push_back(0);
		PutU64(out, entry.size);
		PutU64(out, FileTimeValue(entry.mtime));
		PutI32(out, entry.imageW);
		PutI32(out, entry.imageH);
	}
	return out;
}

bool Decode(const std::wstring& root, const std::vector<uint8_t>& data, std::vector<Entry>& entries)
{
	entries.clear();
	size_t offset = 0;
	uint32_t magic = 0;
	uint32_t version = 0;
	uint32_t count = 0;
	if (!GetU32(data, offset, magic) || magic != kDirCacheMagic) return false;
	if (!GetU32(data, offset, version) || version != kDirCacheVersion) return false;
	if (!GetU32(data, offset, count) || count > kMaxEntries) return false;

	entries.reserve(count);
	for (uint32_t i = 0; i < count; ++i)
	{
		uint32_t nameChars = 0;
		if (!GetU32(data, offset, nameChars) || nameChars > kMaxNameChars) return false;
		size_t nameBytes = (size_t)nameChars * sizeof(wchar_t);
		if (offset + nameBytes + 1 + 3 + 8 + 8 + 4 + 4 > data.size()) return false;

		Entry entry;
		entry.name.assign((const wchar_t*)(data.data() + offset), nameChars);
		offset += nameBytes;
		entry.isDir = data[offset++] != 0;
		entry.link = data[offset++] != 0;
		offset += 2;
		if (!GetU64(data, offset, entry.size)) return false;
		uint64_t stamp = 0;
		if (!GetU64(data, offset, stamp)) return false;
		entry.mtime = MakeFileTime(stamp);
		if (!GetI32(data, offset, entry.imageW)) return false;
		if (!GetI32(data, offset, entry.imageH)) return false;
		entry.path = JoinPath(root, entry.name);
		entries.push_back(std::move(entry));
	}
	return true;
}
}

// 快照能顶用的前提：它比"目录自身最后一次被改动"还新。目录 mtime 只会因为增删改名而变，
// 关掉程序后在别处增删过文件，mtime 就会晚于快照时间，这张快照就是旧内容。
// 留 2 秒余量：FAT/exFAT 的目录时间戳只有 2 秒精度，太紧会无谓地把好快照判死。
// 这是本项目自创的判定（上游没人做目录快照，见 源码出处台账 第 82 条），
// 判错的代价只是少一次"先贴旧图"，扫描随后会补齐，不会显示错内容。
constexpr sqlite3_int64 kSnapshotSlackMs = 2000;

sqlite3_int64 UnixMsFromFileTime(const FILETIME& ft)
{
	// FILETIME 是"1601-01-01 起的 100 纳秒数"，先折到 1970 纪元再除成毫秒。
	const uint64_t ticks = FileTimeValue(ft);
	const uint64_t epochDiff = 116444736000000000ULL;
	if (ticks <= epochDiff) return 0;
	return (sqlite3_int64)((ticks - epochDiff) / 10000ULL);
}

bool SnapshotStillValid(const std::wstring& path, sqlite3_int64 updated)
{
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (!GetFileAttributesExW(ApiPath(path).c_str(), GetFileExInfoStandard, &data)) return false;
	if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
	return UnixMsFromFileTime(data.ftLastWriteTime) <= updated + kSnapshotSlackMs;
}

bool DirCacheLoad(const std::wstring& path, std::vector<Entry>& entries)
{
	entries.clear();
	if (path.empty()) return false;

	std::vector<uint8_t> blob;
	sqlite3_int64 updated = 0;
	{
		std::lock_guard<std::mutex> lock(gDirDbMutex);
		if (!OpenLocked()) return false;

		StatementGuard statement;
		if (!PrepareLocked("SELECT updated, entries FROM DirectorySnapshots WHERE path=?1;",
			&statement.ref()))
			return false;
		BindText(statement, 1, Utf8(path));
		if (sqlite3_step(statement) == SQLITE_ROW)
		{
			updated = sqlite3_column_int64(statement, 0);
			const void* data = sqlite3_column_blob(statement, 1);
			int bytes = sqlite3_column_bytes(statement, 1);
			if (data && bytes > 0 && (size_t)bytes <= kMaxBlobBytes)
				blob.assign((const uint8_t*)data, (const uint8_t*)data + bytes);
		}
	}

	if (blob.empty()) return false;
	if (!SnapshotStillValid(path, updated))
	{
		// 过期就地删掉：留着只会让每次进目录都白查一遍。
		DirCacheInvalidate(path);
		return false;
	}
	return Decode(path, blob, entries);
}

bool DirCacheStore(const std::wstring& path, const std::vector<Entry>& entries)
{
	if (path.empty()) return false;
	std::vector<uint8_t> blob = Encode(entries);
	if (blob.empty() || blob.size() > kMaxBlobBytes) return false;

	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!OpenLocked()) return false;
	if (!ExecLocked("BEGIN IMMEDIATE;")) return false;

	bool ok = false;
	sqlite3_stmt* statement = nullptr;
	if (PrepareLocked("INSERT OR REPLACE INTO DirectorySnapshots (path, updated, entries) "
		"VALUES (?1, ?2, ?3);", &statement))
	{
		BindText(statement, 1, Utf8(path));
		sqlite3_bind_int64(statement, 2, DirNowMs());
		sqlite3_bind_blob(statement, 3, blob.data(), (int)blob.size(), SQLITE_TRANSIENT);
		ok = sqlite3_step(statement) == SQLITE_DONE;
		sqlite3_finalize(statement);
	}

	if (ok) ok = ExecLocked("COMMIT;");
	if (!ok) ExecLocked("ROLLBACK;");
	if (ok)
	{
		// 只保留最近 2000 条。写法换掉的原因：原来的
		//   DELETE ... WHERE path NOT IN (SELECT path ... ORDER BY updated DESC LIMIT 2000)
		// 每写一条快照都要把整张表按 updated 排序一遍（没有索引），且是在持锁时做。
		// 现在先取"第 2000 条新的那条"的时间戳，凡比它老的直接删，配合上面的索引
		// 只走索引、不排序。vcpkg 的 sqlite3 没开 SQLITE_ENABLE_UPDATE_DELETE_LIMIT，
		// 所以不能用官方文档里 DELETE ... ORDER BY ... LIMIT 那种写法。
		ExecLocked("DELETE FROM DirectorySnapshots WHERE updated < ("
			"SELECT updated FROM DirectorySnapshots ORDER BY updated DESC LIMIT 1 OFFSET 1999);");
	}
	return ok;
}

void DirCacheInvalidate(const std::wstring& path)
{
	if (path.empty()) return;
	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!OpenLocked()) return;
	sqlite3_stmt* statement = nullptr;
	if (!PrepareLocked("DELETE FROM DirectorySnapshots WHERE path=?1;", &statement)) return;
	BindText(statement, 1, Utf8(path));
	sqlite3_step(statement);
	sqlite3_finalize(statement);
}

// 过滤开关一变，所有目录快照里存的都是按旧开关筛过的条目，整体作废。
// 表上限 2000 行，代价就是下次进目录重扫一次。
void DirCacheClearAll()
{
	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!OpenLocked()) return;
	sqlite3_stmt* statement = nullptr;
	if (!PrepareLocked("DELETE FROM DirectorySnapshots;", &statement)) return;
	sqlite3_step(statement);
	sqlite3_finalize(statement);
}

bool DirViewLoad(const std::wstring& path, int& view)
{
	if (path.empty()) return false;
	view = ViewDetails;
	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!OpenLocked()) return false;

	sqlite3_stmt* statement = nullptr;
	if (!PrepareLocked("SELECT mode FROM DirectoryViews WHERE path=?1;", &statement)) return false;
	BindText(statement, 1, Utf8(path));
	bool found = false;
	if (sqlite3_step(statement) == SQLITE_ROW)
	{
		int stored = sqlite3_column_int(statement, 0);
		if (stored >= ViewLargeIcon && stored <= ViewExtraLarge)
		{
			view = stored;
			found = true;
		}
	}
	sqlite3_finalize(statement);
	return found;
}

void DirViewStore(const std::wstring& path, int view)
{
	if (path.empty() || view < ViewLargeIcon || view > ViewExtraLarge) return;
	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!OpenLocked()) return;
	if (!ExecLocked("BEGIN IMMEDIATE;")) return;

	bool ok = false;
	sqlite3_stmt* statement = nullptr;
	if (PrepareLocked("INSERT OR REPLACE INTO DirectoryViews (path, mode, updated) "
		"VALUES (?1, ?2, ?3);", &statement))
	{
		BindText(statement, 1, Utf8(path));
		sqlite3_bind_int(statement, 2, view);
		sqlite3_bind_int64(statement, 3, DirNowMs());
		ok = sqlite3_step(statement) == SQLITE_DONE;
		sqlite3_finalize(statement);
	}
	if (ok) ok = ExecLocked("COMMIT;");
	if (!ok) ExecLocked("ROLLBACK;");
	if (ok)
	{
		ExecLocked("DELETE FROM DirectoryViews WHERE path NOT IN ("
			"SELECT path FROM DirectoryViews ORDER BY updated DESC LIMIT 2000);");
	}
}

void DirCacheClose()
{
	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!gDirDb) return;
	sqlite3_wal_checkpoint_v2(gDirDb, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
	sqlite3_close(gDirDb);
	gDirDb = nullptr;
}

