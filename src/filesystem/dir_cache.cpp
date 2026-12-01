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

bool ColumnExistsLocked(const char* table, const char* column)
{
	// pragma_table_info 是表值函数，参数不能用绑定，只能拼进 SQL；
	// table / column 都是代码里的字面量，不存在注入面。
	std::string sql = std::string("SELECT 1 FROM pragma_table_info('") + table +
		"') WHERE name='" + column + "';";
	sqlite3_stmt* statement = nullptr;
	if (!PrepareLocked(sql.c_str(), &statement)) return false;
	bool found = sqlite3_step(statement) == SQLITE_ROW;
	sqlite3_finalize(statement);
	return found;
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

// 旧库是按老 schema 建的。SQLite 没有 ADD COLUMN IF NOT EXISTS，只能先查再补；
// 身份索引必须等列补上之后再建，否则那一步会直接报错。
bool MigrateLocked()
{
	if (!ColumnExistsLocked("DirectorySnapshots", "volume") &&
		!ExecLocked("ALTER TABLE DirectorySnapshots ADD COLUMN volume INTEGER NOT NULL DEFAULT 0;"))
		return false;
	if (!ColumnExistsLocked("DirectorySnapshots", "fileid") &&
		!ExecLocked("ALTER TABLE DirectorySnapshots ADD COLUMN fileid BLOB;"))
		return false;
	if (!ColumnExistsLocked("DirectoryViews", "volume") &&
		!ExecLocked("ALTER TABLE DirectoryViews ADD COLUMN volume INTEGER NOT NULL DEFAULT 0;"))
		return false;
	if (!ColumnExistsLocked("DirectoryViews", "fileid") &&
		!ExecLocked("ALTER TABLE DirectoryViews ADD COLUMN fileid BLOB;"))
		return false;
	if (!ExecLocked("CREATE INDEX IF NOT EXISTS DirectorySnapshotsIdentity"
		" ON DirectorySnapshots(volume, fileid);"))
		return false;
	return ExecLocked("CREATE INDEX IF NOT EXISTS DirectoryViewsIdentity"
		" ON DirectoryViews(volume, fileid);");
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
		" entries BLOB NOT NULL,"
		// 目录身份：卷序列号 + 128 位文件 id。路径可以变（改名、移动），这两个不会。
		" volume INTEGER NOT NULL DEFAULT 0,"
		" fileid BLOB);"
		// 裁剪要按 updated 找"最老的一条"，没有索引就只能每次全表排序：
		// SQLite 官方 Query Planning 文档写明"没有合适索引时 ORDER BY 必须单独排一遍，
		// 代价 K·logK，且整份输出先进临时存储"（sqlite.org/queryplanner.html）。
		// 加了这个索引，裁剪变成沿索引走到底，不再建临时 B 树。
		"CREATE INDEX IF NOT EXISTS DirectorySnapshotsUpdated"
		" ON DirectorySnapshots(updated);"
		"CREATE TABLE IF NOT EXISTS DirectoryViews ("
		" path TEXT COLLATE NOCASE PRIMARY KEY,"
		" mode INTEGER NOT NULL,"
		" updated INTEGER NOT NULL,"
		// 与快照同理：目录改名/移动后路径变了，视图仍能认回来。
		" volume INTEGER NOT NULL DEFAULT 0,"
		" fileid BLOB);"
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
	return MigrateLocked();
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

// 目录身份：卷序列号 + FILE_ID_INFO 的 128 位 id（GetFileInformationByHandleEx(FileIdInfo)）。
// 改名、移动都不改这两个值，所以它能回答"这是不是同一个目录"。
// FAT/exFAT 上可能取不到，那就当没有身份，行为退回纯路径命中。
// 结构体定义在 filesystem.h（导航层要按值传它）。
DirIdentity QueryDirIdentity(const std::wstring& path)
{
	DirIdentity result;
	HANDLE handle = CreateFileW(ApiPath(path).c_str(), 0,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if (handle == INVALID_HANDLE_VALUE) return result;
	FILE_ID_INFO info{};
	if (GetFileInformationByHandleEx(handle, FileIdInfo, &info, sizeof(info)))
	{
		result.ok = true;
		result.volume = (uint64_t)info.VolumeSerialNumber;
		memcpy(result.id, info.FileId.Identifier, sizeof(result.id));
	}
	CloseHandle(handle);
	return result;
}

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

bool DirCacheLoad(const std::wstring& path, const DirIdentity& identity, std::vector<Entry>& entries)
{
	entries.clear();
	if (path.empty()) return false;

	std::vector<uint8_t> blob;
	sqlite3_int64 updated = 0;
	bool matchedByIdentity = false;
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

		// 路径没命中：可能是目录被改名/移动了。按身份再找一次，
		// 命中就把那条快照改挂到新路径上，下次直接按路径命中。
		if (blob.empty() && identity.ok)
		{
			StatementGuard byId;
			if (PrepareLocked("SELECT updated, entries FROM DirectorySnapshots"
				" WHERE volume=?1 AND fileid=?2;", &byId.ref()) &&
				(sqlite3_bind_int64(byId, 1, (sqlite3_int64)identity.volume), true) &&
				(sqlite3_bind_blob(byId, 2, identity.id, (int)sizeof(identity.id), SQLITE_TRANSIENT), true) &&
				sqlite3_step(byId) == SQLITE_ROW)
			{
				updated = sqlite3_column_int64(byId, 0);
				const void* data = sqlite3_column_blob(byId, 1);
				int bytes = sqlite3_column_bytes(byId, 1);
				if (data && bytes > 0 && (size_t)bytes <= kMaxBlobBytes)
				{
					blob.assign((const uint8_t*)data, (const uint8_t*)data + bytes);
					matchedByIdentity = true;
				}
			}
		}
	}

	if (blob.empty()) return false;
	if (!SnapshotStillValid(path, updated))
	{
		// 过期就地删掉：留着只会让每次进目录都白查一遍。
		DirCacheInvalidate(path);
		return false;
	}
	if (!Decode(path, blob, entries))
	{
		entries.clear();
		return false;
	}
	if (matchedByIdentity)
	{
		// 老行占着旧路径，改挂过来；顺带把身份补齐到当前路径这条记录。
		std::lock_guard<std::mutex> lock(gDirDbMutex);
		sqlite3_stmt* statement = nullptr;
		if (PrepareLocked("UPDATE OR REPLACE DirectorySnapshots SET path=?1"
			" WHERE volume=?2 AND fileid=?3;", &statement))
		{
			BindText(statement, 1, Utf8(path));
			sqlite3_bind_int64(statement, 2, (sqlite3_int64)identity.volume);
			sqlite3_bind_blob(statement, 3, identity.id, (int)sizeof(identity.id), SQLITE_TRANSIENT);
			sqlite3_step(statement);
			sqlite3_finalize(statement);
		}
	}
	return true;
}

// 不给身份的调用点（贴快照以外的场景）就地取一次，行为与合并前一致。
bool DirCacheLoad(const std::wstring& path, std::vector<Entry>& entries)
{
	return DirCacheLoad(path, QueryDirIdentity(path), entries);
}

bool DirCacheStore(const std::wstring& path, const std::vector<Entry>& entries)
{
	if (path.empty()) return false;
	std::vector<uint8_t> blob = Encode(entries);
	if (blob.empty() || blob.size() > kMaxBlobBytes) return false;

	// 目录身份一起写进去，供"路径变了但目录没变"时命中。
	const DirIdentity identity = QueryDirIdentity(path);

	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!OpenLocked()) return false;
	if (!ExecLocked("BEGIN IMMEDIATE;")) return false;

	bool ok = false;
	sqlite3_stmt* statement = nullptr;
	if (PrepareLocked("INSERT OR REPLACE INTO DirectorySnapshots"
		" (path, updated, entries, volume, fileid) VALUES (?1, ?2, ?3, ?4, ?5);", &statement))
	{
		BindText(statement, 1, Utf8(path));
		sqlite3_bind_int64(statement, 2, DirNowMs());
		sqlite3_bind_blob(statement, 3, blob.data(), (int)blob.size(), SQLITE_TRANSIENT);
		sqlite3_bind_int64(statement, 4, (sqlite3_int64)identity.volume);
		if (identity.ok)
			sqlite3_bind_blob(statement, 5, identity.id, (int)sizeof(identity.id), SQLITE_TRANSIENT);
		else
			sqlite3_bind_null(statement, 5);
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
	// 身份要在锁外取；拿不到就只按路径删。
	const DirIdentity identity = QueryDirIdentity(path);

	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!OpenLocked()) return;
	sqlite3_stmt* statement = nullptr;
	if (!PrepareLocked("DELETE FROM DirectorySnapshots WHERE path=?1;", &statement)) return;
	BindText(statement, 1, Utf8(path));
	sqlite3_step(statement);
	sqlite3_finalize(statement);

	// 同一条快照可能挂在旧路径上（改名/移动前存的），一并清掉，
	// 否则它会在"路径查不到 → 按身份命中"那条分支里复活。
	if (identity.ok)
	{
		sqlite3_stmt* byId = nullptr;
		if (PrepareLocked("DELETE FROM DirectorySnapshots WHERE volume=?1 AND fileid=?2;", &byId))
		{
			sqlite3_bind_int64(byId, 1, (sqlite3_int64)identity.volume);
			sqlite3_bind_blob(byId, 2, identity.id, (int)sizeof(identity.id), SQLITE_TRANSIENT);
			sqlite3_step(byId);
			sqlite3_finalize(byId);
		}
	}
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

bool DirViewLoad(const std::wstring& path, const DirIdentity& identity, int& view)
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

	// 路径没命中：目录可能被改名/移动过，按身份再找一次，并把记录改挂到新路径。
	if (!found && identity.ok)
	{
		sqlite3_stmt* byId = nullptr;
		if (PrepareLocked("SELECT mode FROM DirectoryViews WHERE volume=?1 AND fileid=?2;", &byId))
		{
			sqlite3_bind_int64(byId, 1, (sqlite3_int64)identity.volume);
			sqlite3_bind_blob(byId, 2, identity.id, (int)sizeof(identity.id), SQLITE_TRANSIENT);
			if (sqlite3_step(byId) == SQLITE_ROW)
			{
				int stored = sqlite3_column_int(byId, 0);
				if (stored >= ViewLargeIcon && stored <= ViewExtraLarge)
				{
					view = stored;
					found = true;
				}
			}
			sqlite3_finalize(byId);
		}
		if (found)
		{
			sqlite3_stmt* move = nullptr;
			if (PrepareLocked("UPDATE OR REPLACE DirectoryViews SET path=?1"
				" WHERE volume=?2 AND fileid=?3;", &move))
			{
				BindText(move, 1, Utf8(path));
				sqlite3_bind_int64(move, 2, (sqlite3_int64)identity.volume);
				sqlite3_bind_blob(move, 3, identity.id, (int)sizeof(identity.id), SQLITE_TRANSIENT);
				sqlite3_step(move);
				sqlite3_finalize(move);
			}
		}
	}
	return found;
}

bool DirViewLoad(const std::wstring& path, int& view)
{
	return DirViewLoad(path, QueryDirIdentity(path), view);
}

void DirViewStore(const std::wstring& path, int view, const DirIdentity& identity)
{
	if (path.empty() || view < ViewLargeIcon || view > ViewExtraLarge) return;
	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!OpenLocked()) return;
	if (!ExecLocked("BEGIN IMMEDIATE;")) return;

	bool ok = false;
	sqlite3_stmt* statement = nullptr;
	if (PrepareLocked("INSERT OR REPLACE INTO DirectoryViews"
		" (path, mode, updated, volume, fileid) VALUES (?1, ?2, ?3, ?4, ?5);", &statement))
	{
		BindText(statement, 1, Utf8(path));
		sqlite3_bind_int(statement, 2, view);
		sqlite3_bind_int64(statement, 3, DirNowMs());
		sqlite3_bind_int64(statement, 4, (sqlite3_int64)identity.volume);
		if (identity.ok)
			sqlite3_bind_blob(statement, 5, identity.id, (int)sizeof(identity.id), SQLITE_TRANSIENT);
		else
			sqlite3_bind_null(statement, 5);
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

void DirViewStore(const std::wstring& path, int view)
{
	DirViewStore(path, view, QueryDirIdentity(path));
}

void DirCacheClose()
{
	std::lock_guard<std::mutex> lock(gDirDbMutex);
	if (!gDirDb) return;
	sqlite3_wal_checkpoint_v2(gDirDb, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
	sqlite3_close(gDirDb);
	gDirDb = nullptr;
}

