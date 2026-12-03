#include "filesystem/filesystem.h"
#include "filesystem/worker_internal.h"
#include "platform/platform.h"
#include "navigation/navigation.h"
#include "ui/ui.h"

#include <shobjidl.h>
#include <thumbcache.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <unordered_set>
#include <vector>

constexpr int kThumbMaxSize = 1024;

// HBITMAP -> 预乘 alpha 的自上而下 32bpp 像素；函数接管 bitmap 所有权。
static bool BitmapToPayload(HBITMAP bitmap, const std::wstring& path, int size, ThumbPayload& payload)
{
	BITMAP info{};
	GetObjectW(bitmap, sizeof(info), &info);
	if (info.bmWidth <= 0 || info.bmHeight <= 0 || info.bmWidth > 1024 || info.bmHeight > 1024)
	{
		DeleteObject(bitmap);
		return false;
	}

	BITMAPINFO dib{};
	dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	dib.bmiHeader.biWidth = info.bmWidth;
	dib.bmiHeader.biHeight = info.bmHeight; // GetDIBits 不支持负高度，取回后再翻转成自上而下。
	dib.bmiHeader.biPlanes = 1;
	dib.bmiHeader.biBitCount = 32;
	dib.bmiHeader.biCompression = BI_RGB;

	std::vector<uint32_t> pixels((size_t)info.bmWidth * info.bmHeight);
	HDC dc = GetDC(nullptr);
	int lines = GetDIBits(dc, bitmap, 0, info.bmHeight, pixels.data(), &dib, DIB_RGB_COLORS);
	ReleaseDC(nullptr, dc);
	DeleteObject(bitmap);
	if (lines != info.bmHeight) return false;

	// GetDIBits 返回自下而上的行，翻转成自上而下，供 32bpp DIB 直接使用。
	int width = info.bmWidth;
	for (int y = 0; y < info.bmHeight / 2; ++y)
	{
		uint32_t* top = pixels.data() + (size_t)y * width;
		uint32_t* bottom = pixels.data() + (size_t)(info.bmHeight - 1 - y) * width;
		for (int x = 0; x < width; ++x) std::swap(top[x], bottom[x]);
	}

	bool hasAlpha = false;
	bool premultiplied = true;
	for (uint32_t pixel : pixels)
	{
		uint32_t a = pixel >> 24;
		if (!a) continue;
		hasAlpha = true;
		uint32_t b = pixel & 0xFF;
		uint32_t greenCh = (pixel >> 8) & 0xFF;
		uint32_t r = (pixel >> 16) & 0xFF;
		if (r > a || greenCh > a || b > a)
		{
			premultiplied = false;
			break;
		}
	}

	if (!hasAlpha)
	{
		for (uint32_t& pixel : pixels) pixel |= 0xFF000000u;
	}
	else
	{
		// Shell/WIC 有些缩略图给的是直通 alpha，透明边缘的 RGB 仍是彩色；
		// 直接交给 AlphaBlend(AC_SRC_ALPHA) 会在文件夹边缘留下 1px 绿线。
		for (uint32_t& pixel : pixels)
		{
			uint32_t a = pixel >> 24;
			if (!a)
			{
				pixel = 0;
				continue;
			}
			if (!premultiplied)
			{
				uint32_t b = pixel & 0xFF;
				uint32_t greenCh = (pixel >> 8) & 0xFF;
				uint32_t r = (pixel >> 16) & 0xFF;
				pixel = (a << 24) | ((r * a / 255) << 16) | ((greenCh * a / 255) << 8) | (b * a / 255);
			}
		}
	}

	payload.path = path;
	payload.size = size;
	payload.width = info.bmWidth;
	payload.height = info.bmHeight;
	payload.pixels = std::move(pixels);
	ComputeThumbContent(payload.pixels, payload.width, payload.height,
		payload.contentX, payload.contentY, payload.contentW, payload.contentH);
	return true;
}

// 取缩略图：只问 Shell，自己不解码。
// 主路径照 Explorer++（Explorer++/ShellBrowser/HandleThumbnails.cpp）：
//   IThumbnailCache::GetThumbnail(item, 显示尺寸, WTS_EXTRACT | WTS_SCALETOREQUESTEDSIZE)
// 尺寸用当前视图真实像素，而不是固定 256——大图标视图要 256 等于白解码 7 倍像素。
// 拿不到再退回文件图标，交给上层决定是否当作"本视图内没有缩略图"。
bool MakeThumb(const std::wstring& path, int size, ThumbPayload& payload)
{
	payload.iconFallback = false;
	IShellItem* item = nullptr;
	if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item)
		return false;

	UINT request = (UINT)std::clamp(size, 16, kThumbMaxSize);

	IThumbnailCache* cache = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_LocalThumbnailCache, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&cache));
	if (SUCCEEDED(hr) && cache)
	{
		ISharedBitmap* shared = nullptr;
		WTS_CACHEFLAGS flags = WTS_DEFAULT;
		hr = cache->GetThumbnail(item, request,
			(WTS_FLAGS)(WTS_EXTRACT | WTS_SCALETOREQUESTEDSIZE), &shared, &flags, nullptr);
		cache->Release();
		if (SUCCEEDED(hr) && shared)
		{
			HBITMAP bitmap = nullptr;
			bool ok = false;
			if (SUCCEEDED(shared->Detach(&bitmap)) && bitmap)
				ok = BitmapToPayload(bitmap, path, size, payload);
			shared->Release();
			if (ok)
			{
				item->Release();
				return true;
			}
		}
	}

	IShellItemImageFactory* factory = nullptr;
	hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory));
	item->Release();
	if (FAILED(hr) || !factory) return false;

	SIZE iconRequest{ (LONG)request, (LONG)request };
	HBITMAP bitmap = nullptr;
	// 先要真图：系统缩略图缓存在超长路径/冷缓存上偶尔不给（GetThumbnail 返回失败），
	// 但同一个文件用图像工厂还能直接解出来。这里不再一上手就 ICONONLY，
	// 否则明明有图也会退回成图标（第 97 条）。
	hr = factory->GetImage(iconRequest, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &bitmap);
	if (FAILED(hr) || !bitmap)
	{
		bitmap = nullptr;
		hr = factory->GetImage(iconRequest, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &bitmap);
		if (FAILED(hr) || !bitmap)
		{
			factory->Release();
			return false;
		}
		payload.iconFallback = true;
	}
	factory->Release();
	return BitmapToPayload(bitmap, path, size, payload);
}

// 只查系统缓存，不抽取（WTS_INCACHEONLY）。给首帧同步探测用：
// 已经缓存过的条目在第一次绘制时就能拿到真图，不用先闪一下文件图标。
bool MakeThumbCachedOnly(const std::wstring& path, int size, ThumbPayload& payload)
{
	payload.iconFallback = false;
	IShellItem* item = nullptr;
	if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item)
		return false;

	IThumbnailCache* cache = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_LocalThumbnailCache, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&cache));
	if (FAILED(hr) || !cache)
	{
		item->Release();
		return false;
	}

	ISharedBitmap* shared = nullptr;
	WTS_CACHEFLAGS flags = WTS_DEFAULT;
	hr = cache->GetThumbnail(item, (UINT)std::clamp(size, 16, kThumbMaxSize),
		(WTS_FLAGS)(WTS_INCACHEONLY | WTS_SCALETOREQUESTEDSIZE), &shared, &flags, nullptr);
	item->Release();
	cache->Release();
	if (FAILED(hr) || !shared) return false;

	HBITMAP bitmap = nullptr;
	bool ok = false;
	if (SUCCEEDED(shared->Detach(&bitmap)) && bitmap)
		ok = BitmapToPayload(bitmap, path, size, payload);
	shared->Release();
	if (ok)
	{
		// 系统缓存里的图明显小于请求尺寸（典型：缓存只有 48 的文件夹预览，请求的是 96），
		// 当成"没命中"，交给正常抽取按请求尺寸重新生成。
		// 原来只对图片/视频做这个判断，文件夹就用着 48 的图，大图标视图里整格只有中图标那么大。
		int longest = payload.contentW > payload.contentH ? payload.contentW : payload.contentH;
		if (longest > 0 && longest * 4 < size * 3) ok = false;
	}
	return ok;
}

// 强制重新抽取：文件内容变了、系统缓存里还是旧预览时用。
// IThumbnailCache + WTS_FORCEEXTRACTION 明确要求 Shell 重新生成（文档："Ignore cache"）。
bool MakeThumbForced(const std::wstring& path, int size, ThumbPayload& payload)
{
	IShellItem* item = nullptr;
	if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item)
		return MakeThumb(path, size, payload);

	IThumbnailCache* cache = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_LocalThumbnailCache, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&cache));
	if (FAILED(hr) || !cache)
	{
		item->Release();
		return MakeThumb(path, size, payload);
	}

	UINT request = (UINT)std::clamp(size, 16, kThumbMaxSize);
	ISharedBitmap* shared = nullptr;
	WTS_CACHEFLAGS cacheFlags = WTS_DEFAULT;
	hr = cache->GetThumbnail(item, request,
		(WTS_FLAGS)(WTS_FORCEEXTRACTION | WTS_SCALETOREQUESTEDSIZE), &shared, &cacheFlags, nullptr);
	item->Release();
	cache->Release();

	bool ok = false;
	if (SUCCEEDED(hr) && shared)
	{
		// Detach 直接交出位图所有权，由我们负责 DeleteObject。
		HBITMAP bitmap = nullptr;
		if (SUCCEEDED(shared->Detach(&bitmap)) && bitmap)
			ok = BitmapToPayload(bitmap, path, size, payload);
		shared->Release();
	}
	if (!ok) return MakeThumb(path, size, payload);
	return true;
}
