#include "filesystem/filesystem.h"
#include "platform/platform.h"

#include <windows.h>
#include <wincodec.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace
{
constexpr sqlite3_int64 kAccessRefreshMs = 60LL * 60LL * 1000LL;
constexpr int kPngType = 1; // digikam DatabaseThumbnail::PNG
// 缓存代次，借用 orientationHint 这一列（我们从不使用方向提示）。
// 旧版本把"只拿到文件图标"的结果也写进了缓存，那些行必须一次性作废，
// 否则视频永远显示图标、再也不会重新抽帧。改这个值 = 让旧行全部视为未命中。
// 代次 3：旧版本还用首帧同步探测把系统缓存里的 96 图按 144 存过，
// 那些"小图占大坑"的行同样不能再用。
// 代次 4：旧版本对文件夹也接受"缓存里只有 48"的小图并按 96 存下，
// 大图标视图因此永远拿不到 96 的预览；这批行一起作废。
// 代次 5：装了第三方缩略图扩展（Icaros 接管 .webp 等）之后，旧版本在
// "Shell 只给图标"时写下的行不再可信；一并作废，让它们按新扩展重抽一次。
constexpr int kThumbGeneration = 5;

std::mutex gDbMutex;
sqlite3* gDb = nullptr;
std::wstring gDbPath;

std::mutex gWicMutex;
IWICImagingFactory* gWic = nullptr;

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

sqlite3_int64 NowCacheMs()
{
	using namespace std::chrono;
	return (sqlite3_int64)duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool Exec(const char* sql)
{
	if (!gDb || !sql) return false;
	char* error = nullptr;
	int rc = sqlite3_exec(gDb, sql, nullptr, nullptr, &error);
	if (error) sqlite3_free(error);
	return rc == SQLITE_OK;
}

bool Prepare(const char* sql, sqlite3_stmt** statement)
{
	*statement = nullptr;
	if (!gDb || !sql) return false;
	return sqlite3_prepare_v2(gDb, sql, -1, statement, nullptr) == SQLITE_OK;
}

void BindText(sqlite3_stmt* statement, int index, const std::string& value)
{
	sqlite3_bind_text(statement, index, value.c_str(), (int)value.size(), SQLITE_TRANSIENT);
}

bool CreateSchemaLocked()
{
	static const char* schema =
		"CREATE TABLE IF NOT EXISTS Thumbnails ("
		" id INTEGER PRIMARY KEY,"
		" type INTEGER NOT NULL,"
		" modificationDate INTEGER NOT NULL,"
		" orientationHint INTEGER NOT NULL DEFAULT 0,"
		" thumbSize INTEGER NOT NULL DEFAULT 0,"
		" data BLOB NOT NULL);"
		"CREATE TABLE IF NOT EXISTS UniqueHashes ("
		" uniqueHash TEXT,"
		" fileSize INTEGER,"
		" thumbId INTEGER,"
		" UNIQUE(uniqueHash, fileSize));"
		"CREATE TABLE IF NOT EXISTS FilePaths ("
		" path TEXT PRIMARY KEY,"
		" thumbId INTEGER NOT NULL,"
		" fileSize INTEGER NOT NULL,"
		" modified INTEGER NOT NULL,"
		" lastAccess INTEGER NOT NULL DEFAULT 0);"
		"CREATE TABLE IF NOT EXISTS CustomIdentifiers ("
		" identifier TEXT,"
		" thumbId INTEGER,"
		" UNIQUE(identifier));"
		"CREATE TABLE IF NOT EXISTS Settings ("
		" keyword TEXT NOT NULL UNIQUE,"
		" value TEXT);"
		"CREATE INDEX IF NOT EXISTS id_uniqueHashes ON UniqueHashes (thumbId);"
		"CREATE INDEX IF NOT EXISTS id_filePaths ON FilePaths (thumbId);"
		"CREATE INDEX IF NOT EXISTS id_customIdentifiers ON CustomIdentifiers (thumbId);"
		"CREATE TRIGGER IF NOT EXISTS delete_thumbnails DELETE ON Thumbnails"
		" BEGIN"
		"  DELETE FROM UniqueHashes WHERE UniqueHashes.thumbId = OLD.id;"
		"  DELETE FROM FilePaths WHERE FilePaths.thumbId = OLD.id;"
		"  DELETE FROM CustomIdentifiers WHERE CustomIdentifiers.thumbId = OLD.id;"
		" END;"
		"PRAGMA user_version = 1;";
	return Exec(schema);
}

bool OpenLocked()
{
	if (gDb) return true;

	CreateDirectoryW(CacheDirectory().c_str(), nullptr);
	gDbPath = CacheDirectory() + L"\\thumbnails.db";
	std::string file = Utf8(gDbPath);
	int rc = sqlite3_open_v2(file.c_str(), &gDb,
		SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
	if (rc != SQLITE_OK)
	{
		if (gDb) sqlite3_close(gDb);
		gDb = nullptr;
		return false;
	}

	sqlite3_busy_timeout(gDb, 3000);
	Exec("PRAGMA journal_mode=WAL;");
	Exec("PRAGMA synchronous=NORMAL;");
	Exec("PRAGMA auto_vacuum=INCREMENTAL;");
	if (!CreateSchemaLocked())
	{
		sqlite3_close(gDb);
		gDb = nullptr;
		return false;
	}
	// 老库没有 thumbSize 列：补上。补不上（已存在）就当作正常。
	// 旧行的 thumbSize=0，任何尺寸都匹配不上，等于自然作废。
	Exec("ALTER TABLE Thumbnails ADD COLUMN thumbSize INTEGER NOT NULL DEFAULT 0;");
	return true;
}

sqlite3_int64 FileBytes(const std::wstring& path)
{
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (!GetFileAttributesExW(ApiPath(path).c_str(), GetFileExInfoStandard, &data)) return 0;
	ULARGE_INTEGER size{};
	size.LowPart = data.nFileSizeLow;
	size.HighPart = data.nFileSizeHigh;
	return (sqlite3_int64)size.QuadPart;
}

sqlite3_int64 DatabaseBytesLocked()
{
	sqlite3_int64 total = FileBytes(gDbPath);
	total += FileBytes(gDbPath + L"-wal");
	return total;
}

void DeletePathLocked(const std::wstring& path)
{
	sqlite3_stmt* statement = nullptr;
	if (!Prepare("DELETE FROM Thumbnails WHERE id IN "
		"(SELECT thumbId FROM FilePaths WHERE path=?1);", &statement)) return;
	BindText(statement, 1, Utf8(path));
	sqlite3_step(statement);
	sqlite3_finalize(statement);

	// Trigger 会清理 FilePaths；这里兜住旧库或异常情况。
	if (!Prepare("DELETE FROM FilePaths WHERE path=?1;", &statement)) return;
	BindText(statement, 1, Utf8(path));
	sqlite3_step(statement);
	sqlite3_finalize(statement);
}

void DeleteTreeLocked(const std::wstring& root)
{
	std::wstring prefix = root;
	if (!prefix.empty() && prefix.back() != L'\\') prefix.push_back(L'\\');

	sqlite3_stmt* statement = nullptr;
	if (!Prepare("DELETE FROM Thumbnails WHERE id IN "
		"(SELECT thumbId FROM FilePaths WHERE path=?1 OR substr(path,1,length(?2))=?2);",
		&statement)) return;
	BindText(statement, 1, Utf8(root));
	BindText(statement, 2, Utf8(prefix));
	sqlite3_step(statement);
	sqlite3_finalize(statement);

	if (!Prepare("DELETE FROM FilePaths WHERE path=?1 OR substr(path,1,length(?2))=?2;",
		&statement)) return;
	BindText(statement, 1, Utf8(root));
	BindText(statement, 2, Utf8(prefix));
	sqlite3_step(statement);
	sqlite3_finalize(statement);
}

void RemoveOrphansLocked()
{
	Exec("DELETE FROM Thumbnails WHERE id NOT IN ("
		"SELECT thumbId FROM FilePaths "
		"UNION SELECT thumbId FROM UniqueHashes "
		"UNION SELECT thumbId FROM CustomIdentifiers);");
}

void PruneLocked()
{
	if (g.cacheLimitMB <= 0) return;
	sqlite3_int64 limit = (sqlite3_int64)g.cacheLimitMB * 1024LL * 1024LL;
	sqlite3_int64 bytes = DatabaseBytesLocked();
	if (bytes <= limit) return;

	for (int pass = 0; pass < 4 && bytes > limit; ++pass)
	{
		Exec("DELETE FROM Thumbnails WHERE id IN ("
			"SELECT t.id FROM Thumbnails t "
			"LEFT JOIN FilePaths f ON f.thumbId=t.id "
			"ORDER BY COALESCE(f.lastAccess,0) ASC "
			"LIMIT (SELECT CASE WHEN COUNT(*)/10 < 1 THEN 1 ELSE COUNT(*)/10 END FROM Thumbnails));");
		Exec("PRAGMA incremental_vacuum(128);");
		bytes = DatabaseBytesLocked();
	}
	Exec("PRAGMA wal_checkpoint(TRUNCATE);");
}

bool EnsureWicLocked()
{
	if (gWic) return true;
	HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&gWic));
	return SUCCEEDED(hr) && gWic;
}

bool PngEncode(const std::vector<uint32_t>& pixels, int width, int height,
	std::vector<uint8_t>& output)
{
	output.clear();
	if (width <= 0 || height <= 0 || pixels.size() != (size_t)width * (size_t)height)
		return false;

	std::lock_guard<std::mutex> lock(gWicMutex);
	if (!EnsureWicLocked()) return false;

	// WIC 的 PNG 编码使用直通 alpha；缓存里是预乘 alpha，先还原。
	std::vector<uint32_t> bgra(pixels.size());
	for (size_t i = 0; i < pixels.size(); ++i)
	{
		uint32_t pixel = pixels[i];
		uint32_t a = pixel >> 24;
		if (!a)
		{
			bgra[i] = 0;
			continue;
		}
		uint32_t b = pixel & 0xFF;
		uint32_t greenCh = (pixel >> 8) & 0xFF;
		uint32_t r = (pixel >> 16) & 0xFF;
		b = (std::min)(255u, (b * 255u + a / 2) / a);
		greenCh = (std::min)(255u, (greenCh * 255u + a / 2) / a);
		r = (std::min)(255u, (r * 255u + a / 2) / a);
		bgra[i] = (a << 24) | (r << 16) | (greenCh << 8) | b;
	}

	IStream* stream = nullptr;
	if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) return false;

	IWICBitmapEncoder* encoder = nullptr;
	IWICBitmapFrameEncode* frame = nullptr;
	IPropertyBag2* properties = nullptr;
	bool ok = false;

	do
	{
		if (FAILED(gWic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || !encoder) break;
		if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
		if (FAILED(encoder->CreateNewFrame(&frame, &properties)) || !frame) break;
		if (FAILED(frame->Initialize(properties))) break;

		WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
		if (FAILED(frame->SetSize((UINT)width, (UINT)height))) break;
		if (FAILED(frame->SetPixelFormat(&format))) break;
		if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA)) break;
		if (FAILED(frame->WritePixels((UINT)height, (UINT)width * 4,
			(UINT)(bgra.size() * sizeof(uint32_t)), (BYTE*)bgra.data()))) break;
		if (FAILED(frame->Commit())) break;
		if (FAILED(encoder->Commit())) break;

		STATSTG stat{};
		if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) break;
		LARGE_INTEGER zero{};
		if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) break;
		output.resize((size_t)stat.cbSize.QuadPart);
		ULONG read = 0;
		if (!output.empty())
		{
			if (FAILED(stream->Read(output.data(), (ULONG)output.size(), &read))) break;
			output.resize(read);
		}
		ok = !output.empty();
	} while (false);

	if (frame) frame->Release();
	if (properties) properties->Release();
	if (encoder) encoder->Release();
	if (stream) stream->Release();
	return ok;
}

bool PngDecode(const std::vector<uint8_t>& input, int& width, int& height,
	std::vector<uint32_t>& pixels)
{
	width = height = 0;
	pixels.clear();
	if (input.empty()) return false;

	std::lock_guard<std::mutex> lock(gWicMutex);
	if (!EnsureWicLocked()) return false;

	IStream* stream = nullptr;
	IWICBitmapDecoder* decoder = nullptr;
	IWICBitmapFrameDecode* frame = nullptr;
	IWICFormatConverter* converter = nullptr;
	bool ok = false;

	do
	{
		if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) break;
		ULONG written = 0;
		if (FAILED(stream->Write(input.data(), (ULONG)input.size(), &written)) ||
			written != (ULONG)input.size()) break;
		LARGE_INTEGER zero{};
		if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) break;

		if (FAILED(gWic->CreateDecoderFromStream(stream, nullptr,
			WICDecodeMetadataCacheOnDemand, &decoder)) || !decoder) break;
		if (FAILED(decoder->GetFrame(0, &frame)) || !frame) break;
		if (FAILED(gWic->CreateFormatConverter(&converter)) || !converter) break;
		if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
			WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) break;

		UINT w = 0, h = 0;
		if (FAILED(converter->GetSize(&w, &h)) || !w || !h || w > 1024 || h > 1024) break;
		pixels.resize((size_t)w * h);
		if (FAILED(converter->CopyPixels(nullptr, w * 4, (UINT)(pixels.size() * 4),
			(BYTE*)pixels.data()))) break;
		width = (int)w;
		height = (int)h;
		ok = true;
	} while (false);

	if (converter) converter->Release();
	if (frame) frame->Release();
	if (decoder) decoder->Release();
	if (stream) stream->Release();
	return ok;
}
}

void ComputeThumbContent(const std::vector<uint32_t>& pixels, int width, int height,
	int& x, int& y, int& w, int& h)
{
	x = 0;
	y = 0;
	w = width;
	h = height;
	if (width <= 0 || height <= 0 || pixels.size() != (size_t)width * (size_t)height) return;

	int minX = width, minY = height, maxX = -1, maxY = -1;
	for (int row = 0; row < height; ++row)
	{
		const uint32_t* source = pixels.data() + (size_t)row * width;
		for (int column = 0; column < width; ++column)
		{
			if ((source[column] >> 24) <= 8) continue;
			if (column < minX) minX = column;
			if (column > maxX) maxX = column;
			if (row < minY) minY = row;
			if (row > maxY) maxY = row;
		}
	}
	if (maxX < minX || maxY < minY) return;
	x = minX;
	y = minY;
	w = maxX - minX + 1;
	h = maxY - minY + 1;
}

bool ThumbCacheOpen()
{
	std::lock_guard<std::mutex> lock(gDbMutex);
	return OpenLocked();
}

void ThumbCachePruneNow()
{
	std::lock_guard<std::mutex> lock(gDbMutex);
	if (!OpenLocked()) return;
	PruneLocked();
}

void ThumbCacheClose()
{	{
		std::lock_guard<std::mutex> lock(gDbMutex);
		if (gDb)
		{
			sqlite3_wal_checkpoint_v2(gDb, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
			sqlite3_close(gDb);
			gDb = nullptr;
		}
	}
	std::lock_guard<std::mutex> lock(gWicMutex);
	if (gWic)
	{
		gWic->Release();
		gWic = nullptr;
	}
}

bool ThumbCacheLoad(const std::wstring& path, uint64_t fileSize, uint64_t stamp, int size,
	ThumbPayload& payload)
{
	std::vector<uint8_t> blob;
	{
		std::lock_guard<std::mutex> lock(gDbMutex);
		if (!OpenLocked()) return false;

		sqlite3_stmt* statement = nullptr;
		if (!Prepare("SELECT t.data, f.fileSize, f.modified, f.lastAccess "
			"FROM FilePaths f JOIN Thumbnails t ON t.id=f.thumbId "
			"WHERE f.path=?1 AND t.orientationHint=?2 AND t.thumbSize=?3;",
			&statement)) return false;

		BindText(statement, 1, Utf8(path));
		sqlite3_bind_int(statement, 2, kThumbGeneration);
		sqlite3_bind_int(statement, 3, size);
		bool stale = false;
		sqlite3_int64 lastAccess = 0;
		if (sqlite3_step(statement) == SQLITE_ROW)
		{
			sqlite3_int64 storedSize = sqlite3_column_int64(statement, 1);
			sqlite3_int64 modified = sqlite3_column_int64(statement, 2);
			lastAccess = sqlite3_column_int64(statement, 3);
			const void* data = sqlite3_column_blob(statement, 0);
			int bytes = sqlite3_column_bytes(statement, 0);
			if ((uint64_t)storedSize == fileSize && (uint64_t)modified == stamp &&
				data && bytes > 0)
			{
				blob.assign((const uint8_t*)data, (const uint8_t*)data + bytes);
			}
			else
			{
				stale = true;
			}
		}
		sqlite3_finalize(statement);

		if (stale)
		{
			DeletePathLocked(path);
			return false;
		}
		if (blob.empty()) return false;

		sqlite3_int64 now = NowCacheMs();
		if (now - lastAccess > kAccessRefreshMs)
		{
			sqlite3_stmt* update = nullptr;
			if (Prepare("UPDATE FilePaths SET lastAccess=?1 WHERE path=?2;", &update))
			{
				sqlite3_bind_int64(update, 1, now);
				BindText(update, 2, Utf8(path));
				sqlite3_step(update);
				sqlite3_finalize(update);
			}
		}
	}

	int width = 0, height = 0;
	std::vector<uint32_t> pixels;
	if (!PngDecode(blob, width, height, pixels)) return false;

	payload.path = path;
	payload.width = width;
	payload.height = height;
	payload.pixels = std::move(pixels);
	ComputeThumbContent(payload.pixels, payload.width, payload.height,
		payload.contentX, payload.contentY, payload.contentW, payload.contentH);

	// 图片/视频存进来的是"比目标尺寸小一圈"的旧图（早期首帧探测把系统缓存里的
	// 96 图按 144 存了）：这一行必须作废，否则这张小图会被永远当成目标尺寸返回，
	// 表现就是同一排里混着几个明显小一号的图。
	if (IsImageFile(path) || IsVideoFile(path))
	{
		int longest = payload.contentW > payload.contentH ? payload.contentW : payload.contentH;
		if (longest > 0 && longest * 4 < size * 3)
		{
			ThumbCacheInvalidate(path);
			return false;
		}
	}
	return true;
}

bool ThumbCacheStore(const std::wstring& path, uint64_t fileSize, uint64_t stamp,
	const ThumbPayload& payload)
{
	std::vector<uint8_t> png;
	if (!PngEncode(payload.pixels, payload.width, payload.height, png)) return false;

	std::lock_guard<std::mutex> lock(gDbMutex);
	if (!OpenLocked()) return false;

	sqlite3_int64 id = -1;
	sqlite3_stmt* statement = nullptr;
	if (Prepare("SELECT thumbId FROM FilePaths WHERE path=?1;", &statement))
	{
		BindText(statement, 1, Utf8(path));
		if (sqlite3_step(statement) == SQLITE_ROW) id = sqlite3_column_int64(statement, 0);
		sqlite3_finalize(statement);
	}

	if (!Exec("BEGIN IMMEDIATE;")) return false;
	bool ok = false;
	sqlite3_int64 now = NowCacheMs();

	if (id >= 0)
	{
		if (Prepare("UPDATE Thumbnails SET type=?1, modificationDate=?2, orientationHint=?3, "
			"thumbSize=?4, data=?5 WHERE id=?6;", &statement))
		{
			sqlite3_bind_int(statement, 1, kPngType);
			sqlite3_bind_int64(statement, 2, (sqlite3_int64)stamp);
			sqlite3_bind_int(statement, 3, kThumbGeneration);
			sqlite3_bind_int(statement, 4, payload.size);
			sqlite3_bind_blob(statement, 5, png.data(), (int)png.size(), SQLITE_TRANSIENT);
			sqlite3_bind_int64(statement, 6, id);
			ok = sqlite3_step(statement) == SQLITE_DONE;
			sqlite3_finalize(statement);
		}
		if (ok && Prepare("UPDATE FilePaths SET fileSize=?1, modified=?2, lastAccess=?3 WHERE path=?4;",
			&statement))
		{
			sqlite3_bind_int64(statement, 1, (sqlite3_int64)fileSize);
			sqlite3_bind_int64(statement, 2, (sqlite3_int64)stamp);
			sqlite3_bind_int64(statement, 3, now);
			BindText(statement, 4, Utf8(path));
			ok = sqlite3_step(statement) == SQLITE_DONE;
			sqlite3_finalize(statement);
		}
	}
	else
	{
		if (Prepare("INSERT INTO Thumbnails (type, modificationDate, orientationHint, thumbSize, data) "
			"VALUES (?1, ?2, ?3, ?4, ?5);", &statement))
		{
			sqlite3_bind_int(statement, 1, kPngType);
			sqlite3_bind_int64(statement, 2, (sqlite3_int64)stamp);
			sqlite3_bind_int(statement, 3, kThumbGeneration);
			sqlite3_bind_int(statement, 4, payload.size);
			sqlite3_bind_blob(statement, 5, png.data(), (int)png.size(), SQLITE_TRANSIENT);
			ok = sqlite3_step(statement) == SQLITE_DONE;
			sqlite3_finalize(statement);
			if (ok) id = sqlite3_last_insert_rowid(gDb);
		}
		if (ok && Prepare("INSERT INTO FilePaths (path, thumbId, fileSize, modified, lastAccess) "
			"VALUES (?1, ?2, ?3, ?4, ?5);", &statement))
		{
			BindText(statement, 1, Utf8(path));
			sqlite3_bind_int64(statement, 2, id);
			sqlite3_bind_int64(statement, 3, (sqlite3_int64)fileSize);
			sqlite3_bind_int64(statement, 4, (sqlite3_int64)stamp);
			sqlite3_bind_int64(statement, 5, now);
			ok = sqlite3_step(statement) == SQLITE_DONE;
			sqlite3_finalize(statement);
		}
	}

	if (ok)
	{
		ok = Exec("COMMIT;");
		if (!ok) Exec("ROLLBACK;");
	}
	else
	{
		Exec("ROLLBACK;");
	}
	if (ok) PruneLocked();
	return ok;
}

// 目录内容变了：把该路径（含子项）的缩略图全部作废，下次重新向 Shell 取图。
void ThumbCacheInvalidate(const std::wstring& path)
{
	if (path.empty()) return;
	std::lock_guard<std::mutex> lock(gDbMutex);
	if (!OpenLocked()) return;
	DeleteTreeLocked(path);
}

void ThumbCacheRenamePath(const std::wstring& oldPath, const std::wstring& newPath, bool directory)
{
	if (oldPath.empty() || newPath.empty() || oldPath == newPath) return;

	std::lock_guard<std::mutex> lock(gDbMutex);
	if (!OpenLocked()) return;
	if (!Exec("BEGIN IMMEDIATE;")) return;

	bool ok = true;
	sqlite3_stmt* statement = nullptr;

	if (directory)
	{
		DeleteTreeLocked(newPath);
		const char* sql = "UPDATE FilePaths SET path=?1 || substr(path,length(?2)+1) "
			"WHERE path=?2 OR substr(path,1,length(?3))=?3;";
		if (Prepare(sql, &statement))
		{
			BindText(statement, 1, Utf8(newPath));
			BindText(statement, 2, Utf8(oldPath));
			std::wstring prefix = oldPath;
			if (!prefix.empty() && prefix.back() != L'\\') prefix.push_back(L'\\');
			BindText(statement, 3, Utf8(prefix));
			ok = sqlite3_step(statement) == SQLITE_DONE;
			sqlite3_finalize(statement);
		}
		else
		{
			ok = false;
		}
	}
	else
	{
		DeletePathLocked(newPath);
		if (Prepare("UPDATE FilePaths SET path=?1 WHERE path=?2;", &statement))
		{
			BindText(statement, 1, Utf8(newPath));
			BindText(statement, 2, Utf8(oldPath));
			ok = sqlite3_step(statement) == SQLITE_DONE;
			sqlite3_finalize(statement);
		}
		else
		{
			ok = false;
		}
	}

	RemoveOrphansLocked();
	if (ok) ok = Exec("COMMIT;");
	if (!ok) Exec("ROLLBACK;");
}
