#include "ui/ui.h"
#include "ui/list_internal.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "app/app.h"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <unordered_map>
#include <unordered_set>
void DrawIconLabel(HDC dc, const std::wstring& text, const RECT& name)
{
	int lineHeight = IconLabelLineHeight(dc);
	int maxLines = IconLabelLines();
	bool ellipsis = g.view != ViewExtraLarge;
	std::vector<IconLabelLine> lines = IconLabelLayout(dc, text, name.right - name.left,
		maxLines, ellipsis);
	for (int i = 0; i < (int)lines.size(); ++i)
	{
		int top = name.top + i * lineHeight;
		RECT lineRect{ name.left, top, name.right, top + lineHeight };
		if (lineRect.bottom > name.bottom) break;
		std::wstring part = text.substr(lines[i].start, lines[i].end - lines[i].start);
		if (lines[i].ellipsis) part += L"...";
		Text(dc, part, lineRect, g.cText, g.fontUi, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
	}
}
// 搜索结果的图标标签：名称在上（可换行），所在路径在下、灰色一行。
static void DrawSearchIconLabel(HDC dc, const Entry& entry, RECT name)
{
	int pathH = IconLabelLineHeight(dc);
	if (name.bottom - name.top <= pathH)
	{
		DrawIconLabel(dc, ListEntryLabel(entry), name);
		return;
	}
	RECT labelRect = name;
	labelRect.bottom -= pathH;
	DrawIconLabel(dc, ListEntryLabel(entry), labelRect);
	RECT pathRect{ name.left, name.bottom - pathH, name.right, name.bottom };
	Text(dc, SearchEntryPath(entry), pathRect, g.cDim, g.fontUi,
		DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

// ---------------------------------------------------------------------------
//  Drawing
// ---------------------------------------------------------------------------

static HICON ShellIconFromLargeList(int iconIndex, int px)
{
	// SHGetFileInfo 的 iIcon 是系统图像列表索引；Jumbo/ExtraLarge 列表复用同一索引。
	// 大图标 96、中图标 48 因此能取到高清图标，而不是把 32px 图标硬拉伸。
	static IImageList* extraLarge = nullptr;
	static IImageList* jumbo = nullptr;
	IImageList*& list = px > S(64) ? jumbo : extraLarge;
	if (!list)
	{
		int type = px > S(64) ? SHIL_JUMBO : SHIL_EXTRALARGE;
		if (FAILED(SHGetImageList(type, IID_IImageList, (void**)&list)))
		{
			list = nullptr;
			return nullptr;
		}
	}
	HICON icon = nullptr;
	if (list && SUCCEEDED(list->GetIcon(iconIndex, ILD_TRANSPARENT, &icon)))
		return icon;
	return nullptr;
}

static HICON CachedPathIcon(const std::wstring& path, int px, bool large)
{
	std::wstring key = path + L"|" + std::to_wstring(px) + (large ? L"|L" : L"|S");
	static std::unordered_map<std::wstring, HICON> cache;
	auto found = cache.find(key);
	if (found != cache.end()) return found->second;

	SHFILEINFOW info{};
	UINT flags = SHGFI_ICON | (large ? SHGFI_LARGEICON : SHGFI_SMALLICON);
	HICON icon = nullptr;
	if (SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info), flags)) icon = info.hIcon;
	if (cache.size() > 256)
	{
		for (auto& item : cache)
			if (item.second) DestroyIcon(item.second);
		cache.clear();
	}
	cache[key] = icon;
	return icon;
}

// 有的条目没带 iconLarge（-1），大视图会退化成 32px；这里按路径补取一次系统索引。
static int CachedPathIconIndex(const std::wstring& path)
{
	static std::unordered_map<std::wstring, int> cache;
	auto found = cache.find(path);
	if (found != cache.end()) return found->second;

	SHFILEINFOW info{};
	int index = -1;
	if (SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info), SHGFI_SYSICONINDEX)) index = info.iIcon;
	if (cache.size() > 512) cache.clear();
	cache[path] = index;
	return index;
}

static int IconPixelWidth(HICON icon)
{
	if (!icon) return 0;
	ICONINFO info{};
	if (!GetIconInfo(icon, &info)) return 0;

	int width = 0;
	BITMAP bitmap{};
	if (info.hbmColor && GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap)) width = bitmap.bmWidth;
	else if (info.hbmMask && GetObjectW(info.hbmMask, sizeof(bitmap), &bitmap)) width = bitmap.bmWidth;
	if (info.hbmColor) DeleteObject(info.hbmColor);
	if (info.hbmMask) DeleteObject(info.hbmMask);
	return width;
}

static HICON CachedLargeIcon(int iconIndex, int px)
{
	if (iconIndex < 0) return nullptr;
	uint64_t key = ((uint64_t)(uint32_t)iconIndex << 10) | (uint32_t)px;
	static std::unordered_map<uint64_t, HICON> cache;
	auto found = cache.find(key);
	if (found != cache.end()) return found->second;

	HICON icon = ShellIconFromLargeList(iconIndex, px);
	if (icon)
	{
		if (cache.size() > 384)
		{
			for (auto& item : cache) DestroyIcon(item.second);
			cache.clear();
		}
		cache[key] = icon;
	}
	return icon;
}

// ---------------------------------------------------------------------------
//  图标像素读写 + Catmull-Rom 缩放
// ---------------------------------------------------------------------------

static int ClampByte(double value)
{
	if (value <= 0) return 0;
	if (value >= 255) return 255;
	return (int)(value + 0.5);
}

// Catmull-Rom 核：比双线性保边，放大不糊、缩小不糟。
static double CubicWeight(double t)
{
	t = fabs(t);
	if (t <= 1.0) return 1.5 * t * t * t - 2.5 * t * t + 1.0;
	if (t < 2.0) return -0.5 * t * t * t + 2.5 * t * t - 4.0 * t + 2.0;
	return 0.0;
}

// 预乘 BGRA 的等比缩放，结果居中放进 size×size。
// 放大用 Catmull-Rom；缩小时先按面积（box）平均再插值 —— 4 抽头的核在 256→96 这种
// 0.375 倍缩放下会走样，看着像"小图放大"，其实尺寸是对的但细节全丢了。
static std::vector<uint32_t> ResampleSquare(const uint32_t* source, int sourceW, int sourceH, int size)
{
	std::vector<uint32_t> out((size_t)size * size, 0);
	if (!source || sourceW <= 0 || sourceH <= 0 || size <= 0) return out;

	int drawW = size;
	int drawH = size;
	if (sourceW > sourceH) drawH = (int)((double)size * sourceH / sourceW + 0.5);
	else if (sourceH > sourceW) drawW = (int)((double)size * sourceW / sourceH + 0.5);
	if (drawW <= 0 || drawH <= 0) return out;
	int offsetX = (size - drawW) / 2;
	int offsetY = (size - drawH) / 2;

	if (drawW < sourceW || drawH < sourceH)
	{
		// 面积平均降采样：每个目标像素取它覆盖的那块源像素的平均（预乘通道可直接平均）。
		for (int y = 0; y < drawH; ++y)
		{
			int y0 = (int)((double)y * sourceH / drawH);
			int y1 = (int)((double)(y + 1) * sourceH / drawH);
			if (y1 <= y0) y1 = y0 + 1;
			if (y1 > sourceH) y1 = sourceH;
			for (int x = 0; x < drawW; ++x)
			{
				int x0 = (int)((double)x * sourceW / drawW);
				int x1 = (int)((double)(x + 1) * sourceW / drawW);
				if (x1 <= x0) x1 = x0 + 1;
				if (x1 > sourceW) x1 = sourceW;

				double a = 0;
				double r = 0;
				double greenCh = 0;
				double b = 0;
				int count = 0;
				for (int sy = y0; sy < y1; ++sy)
				{
					for (int sx = x0; sx < x1; ++sx)
					{
						uint32_t c = source[(size_t)sy * sourceW + sx];
						a += (c >> 24) & 0xFF;
						r += (c >> 16) & 0xFF;
						greenCh += (c >> 8) & 0xFF;
						b += c & 0xFF;
						++count;
					}
				}
				if (count <= 0) continue;

				int alpha = ClampByte(a / count);
				if (alpha <= 0) continue;
				int red = ClampByte(r / count);
				int green = ClampByte(greenCh / count);
				int blue = ClampByte(b / count);
				if (red > alpha) red = alpha;
				if (green > alpha) green = alpha;
				if (blue > alpha) blue = alpha;
				out[(size_t)(offsetY + y) * size + (offsetX + x)] =
					((uint32_t)alpha << 24) | ((uint32_t)red << 16) | ((uint32_t)green << 8) | (uint32_t)blue;
			}
		}
		return out;
	}

	for (int y = 0; y < drawH; ++y)
	{
		double sy = ((double)y + 0.5) * sourceH / drawH - 0.5;
		int y0 = (int)floor(sy);
		double fy = sy - y0;
		for (int x = 0; x < drawW; ++x)
		{
			double sx = ((double)x + 0.5) * sourceW / drawW - 0.5;
			int x0 = (int)floor(sx);
			double fx = sx - x0;

			double a = 0;
			double r = 0;
			double greenCh = 0;
			double b = 0;
			for (int j = -1; j <= 2; ++j)
			{
				int srcY = y0 + j;
				if (srcY < 0) srcY = 0;
				if (srcY > sourceH - 1) srcY = sourceH - 1;
				double wy = CubicWeight(fy - j);
				for (int i = -1; i <= 2; ++i)
				{
					int srcX = x0 + i;
					if (srcX < 0) srcX = 0;
					if (srcX > sourceW - 1) srcX = sourceW - 1;
					double w = CubicWeight(fx - i) * wy;
					uint32_t c = source[(size_t)srcY * sourceW + srcX];
					a += ((c >> 24) & 0xFF) * w;
					r += ((c >> 16) & 0xFF) * w;
					greenCh += ((c >> 8) & 0xFF) * w;
					b += (c & 0xFF) * w;
				}
			}

			int alpha = ClampByte(a);
			if (alpha <= 0) continue;
			int red = ClampByte(r);
			int green = ClampByte(greenCh);
			int blue = ClampByte(b);
			if (red > alpha) red = alpha;
			if (green > alpha) green = alpha;
			if (blue > alpha) blue = alpha;
			out[(size_t)(offsetY + y) * size + (offsetX + x)] =
				((uint32_t)alpha << 24) | ((uint32_t)red << 16) | ((uint32_t)green << 8) | (uint32_t)blue;
		}
	}
	return out;
}

struct IconBitmap
{
	int width = 0;
	int height = 0;
	std::vector<uint32_t> pixels;   // 预乘 BGRA
};

// 图标读成像素表：alpha 取彩图的 alpha，再用 AND 掩码把透明的挖掉
// （老图标只有掩码没有 alpha，两种都要看）。
static bool ReadIconPixels(HICON icon, IconBitmap& out)
{
	out = IconBitmap{};
	if (!icon) return false;
	ICONINFO info{};
	if (!GetIconInfo(icon, &info)) return false;
	if (!info.hbmColor)
	{
		if (info.hbmMask) DeleteObject(info.hbmMask);
		return false;
	}

	BITMAP bitmap{};
	GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap);
	int width = bitmap.bmWidth;
	int height = bitmap.bmHeight;
	bool ok = false;
	if (width > 0 && height > 0)
	{
		std::vector<uint32_t> color((size_t)width * height);
		BITMAPINFO header{};
		header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		header.bmiHeader.biWidth = width;
		header.bmiHeader.biHeight = -height;   // 负数 = 自上而下
		header.bmiHeader.biPlanes = 1;
		header.bmiHeader.biBitCount = 32;
		header.bmiHeader.biCompression = BI_RGB;
		HDC dc = CreateCompatibleDC(nullptr);
		ok = dc && GetDIBits(dc, info.hbmColor, 0, (UINT)height, color.data(), &header,
			DIB_RGB_COLORS) == height;

		std::vector<uint8_t> mask;
		int maskStride = ((width + 31) / 32) * 4;
		if (ok && info.hbmMask)
		{
			mask.assign((size_t)maskStride * height, 0);
			BITMAPINFO maskHeader{};
			maskHeader.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			maskHeader.bmiHeader.biWidth = width;
			maskHeader.bmiHeader.biHeight = -height;
			maskHeader.bmiHeader.biPlanes = 1;
			maskHeader.bmiHeader.biBitCount = 1;
			maskHeader.bmiHeader.biCompression = BI_RGB;
			if (GetDIBits(dc, info.hbmMask, 0, (UINT)height, mask.data(), &maskHeader,
				DIB_RGB_COLORS) != height) mask.clear();
		}
		if (dc) DeleteDC(dc);

		if (ok)
		{
			out.width = width;
			out.height = height;
			out.pixels.assign((size_t)width * height, 0);
			for (int y = 0; y < height; ++y)
			{
				for (int x = 0; x < width; ++x)
				{
					size_t index = (size_t)y * width + x;
					uint32_t source = color[index];
					int alpha = (int)(source >> 24);
					if (!mask.empty())
					{
						bool transparent =
							(mask[(size_t)y * maskStride + (x >> 3)] >> (7 - (x & 7))) & 1;
						if (transparent) alpha = 0;
					}
					if (alpha == 0) continue;
					uint32_t blue = (source & 0xFF) * (uint32_t)alpha / 255;
					uint32_t green = ((source >> 8) & 0xFF) * (uint32_t)alpha / 255;
					uint32_t red = ((source >> 16) & 0xFF) * (uint32_t)alpha / 255;
					out.pixels[index] = ((uint32_t)alpha << 24) | (red << 16) | (green << 8) | blue;
				}
			}

			// 有些 32bpp 图标的 alpha 通道整片是 0（只有 AND 掩码有效）：
			// 这时按掩码给不透明像素补上 alpha，否则整张图会画不出来。
			bool anyAlpha = false;
			for (auto& pixel : out.pixels)
			{
				if (pixel >> 24)
				{
					anyAlpha = true;
					break;
				}
			}
			if (!anyAlpha && !mask.empty())
			{
				for (int y = 0; y < height; ++y)
				{
					for (int x = 0; x < width; ++x)
					{
						bool transparent =
							(mask[(size_t)y * maskStride + (x >> 3)] >> (7 - (x & 7))) & 1;
						size_t index = (size_t)y * width + x;
						uint32_t source = color[index];
						out.pixels[index] = transparent ? 0 :
							0xFF000000u | ((source >> 16) & 0xFF) << 16 | ((source >> 8) & 0xFF) << 8 | (source & 0xFF);
					}
				}
			}
		}
	}
	DeleteObject(info.hbmColor);
	if (info.hbmMask) DeleteObject(info.hbmMask);
	return ok;
}

static HBITMAP CreateArgbDib(const std::vector<uint32_t>& pixels, int size)
{
	if (size <= 0 || pixels.size() < (size_t)size * size) return nullptr;
	BITMAPINFO header{};
	header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	header.bmiHeader.biWidth = size;
	header.bmiHeader.biHeight = -size;   // 负数 = 自上而下
	header.bmiHeader.biPlanes = 1;
	header.bmiHeader.biBitCount = 32;
	header.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	HBITMAP bitmap = CreateDIBSection(nullptr, &header, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!bitmap || !bits)
	{
		if (bitmap) DeleteObject(bitmap);
		return nullptr;
	}
	memcpy(bits, pixels.data(), (size_t)size * size * sizeof(uint32_t));
	return bitmap;
}

// 按路径缓存"缩小到目标尺寸的图标"：同一张图每帧重采样太贵。
static HBITMAP ScaledIconBitmap(const std::wstring& path, HICON icon, int sourceSize, int px)
{
	static std::unordered_map<std::wstring, HBITMAP> cache;

	std::wstring key = path + L"|" + std::to_wstring(sourceSize) + L"|" + std::to_wstring(px);
	auto found = cache.find(key);
	if (found != cache.end()) return found->second;

	IconBitmap source;
	if (!ReadIconPixels(icon, source)) return nullptr;
	std::vector<uint32_t> scaled = ResampleSquare(source.pixels.data(), source.width, source.height, px);
	HBITMAP bitmap = CreateArgbDib(scaled, px);
	if (!bitmap) return nullptr;

	if (cache.size() > 256)
	{
		for (auto& item : cache)
			if (item.second) DeleteObject(item.second);
		cache.clear();
	}
	cache[key] = bitmap;
	return bitmap;
}

// 图标按目标尺寸绘制：源与目标同尺寸直接 DrawIconEx；否则自己重采样后 AlphaBlend。
// DrawIconEx 的缩放是最近邻，256px 图标缩到 96px 会一块一块的 ——
// 之前"大图标看着和中图标一样"，就是它把 256 硬压成 96 时糊成了一团。
static void DrawIconAt(HDC dc, const std::wstring& path, HICON icon, int x, int y, int px)
{
	if (!icon) return;
	int side = IconPixelWidth(icon);
	if (side <= 0 || side == px)
	{
		DrawIconEx(dc, x, y, icon, px, px, 0, nullptr, DI_NORMAL);
		return;
	}

	HBITMAP bitmap = ScaledIconBitmap(path, icon, side, px);
	if (!bitmap)
	{
		DrawIconEx(dc, x, y, icon, px, px, 0, nullptr, DI_NORMAL);
		return;
	}

	HDC memory = CreateCompatibleDC(dc);
	if (!memory) return;
	HGDIOBJ old = SelectObject(memory, bitmap);
	BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
	AlphaBlend(dc, x, y, px, px, memory, 0, 0, px, px, blend);
	SelectObject(memory, old);
	DeleteDC(memory);
}

static void DrawShellIconCore(HDC dc, const Entry& entry, int px, RECT box)
{
	int x = box.left + ((box.right - box.left) - px) / 2;
	int y = box.top + ((box.bottom - box.top) - px) / 2;


	// 大图标（96px）：直接贴 Shell 按 96 渲染的那张图，和资源管理器像素同源。
	// 原来走 JUMBO(256) 再自写重采样，观感怎么调都像中图标放大；这条不缩放、不猜。
	if (px > S(48) && px <= S(96))
	{
		HBITMAP shell = CachedShellIconBitmap(entry.path, px);
		if (shell)
		{
			HDC memory = CreateCompatibleDC(dc);
			if (memory)
			{
				HGDIOBJ old = SelectObject(memory, shell);
				BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
				AlphaBlend(dc, x, y, px, px, memory, 0, 0, px, px, blend);
				SelectObject(memory, old);
				DeleteDC(memory);
				return;
			}
		}
	}

	// 中/大图标优先取 ExtraLarge 系统图像列表；索引落到 16px 时不能直接画，
	// 否则 zip 等只有小图标的类型会在 48px 单元格里显得像 16px。
	if (px >= S(48) && px <= S(96))
	{
		HICON high = CachedLargeIcon(entry.iconLarge, px);
		if (high && IconPixelWidth(high) >= S(24))
		{
			DrawIconAt(dc, entry.path, high, x, y, px);
			return;
		}
	}

	// 大/超大：索引缺失时按路径补取系统索引再走 Jumbo，别把 32px 图标放大凑数。
	if (px >= S(48))
	{
		HICON high = CachedLargeIcon(entry.iconLarge, px);
		if (!high) high = CachedLargeIcon(CachedPathIconIndex(entry.path), px);
		if (high && IconPixelWidth(high) >= S(24))
		{
			DrawIconAt(dc, entry.path, high, x, y, px);
			return;
		}

		// 系统里真的只有小图标（zip 之类）：居中画小图，不拉满整格。
		HICON smallIcon = CachedPathIcon(entry.path, px, true);
		if (smallIcon)
		{
			int side = (std::min)(px, S(32));
			int smallX = box.left + ((box.right - box.left) - side) / 2;
			int smallY = box.top + ((box.bottom - box.top) - side) / 2;
			DrawIconEx(dc, smallX, smallY, smallIcon, side, side, 0, nullptr, DI_NORMAL);
			return;
		}
	}

	// exe/lnk/ico 的图标与具体文件绑定，优先从高分辨率系统图像列表取。
	if (!entry.isDir)
	{
		std::wstring ext = ExtensionOf(entry.name);
		if (ext == L".exe" || ext == L".lnk" || ext == L".ico")
		{
			if (px >= S(48))
			{
				HICON hd = CachedLargeIcon(entry.iconLarge, px);
				if (hd)
				{
					DrawIconAt(dc, entry.path, hd, x, y, px);
					return;
				}
			}
			HICON fallback = CachedPathIcon(entry.path, px, px >= S(32));
			if (fallback)
			{
				DrawIconAt(dc, entry.path, fallback, x, y, px);
				return;
			}
		}
	}

	if (px >= S(48))
	{
		HICON hd = CachedLargeIcon(entry.iconLarge, px);
		if (hd)
		{
			DrawIconAt(dc, entry.path, hd, x, y, px);
			return;
		}
	}

	// 16px 用系统小图标列表 + 小图标索引；32px 用大图标列表 + 大图标索引。
	// SHGFI_SYSICONINDEX 返回的索引只对同一次调用返回的图像列表有效。
	bool large = px >= S(32);
	HIMAGELIST list = large ? LargeIcons() : SmallIcons();
	if (!list) return;
	int iconIndex = large ? entry.iconLarge : entry.icon;
	int cx = 0;
	int cy = 0;
	ImageList_GetIconSize(list, &cx, &cy);
	if (cx == px && cy == px)
	{
		ImageList_DrawEx(list, iconIndex, dc, x, y, 0, 0, CLR_NONE, CLR_NONE, ILD_TRANSPARENT);
		return;
	}
	// 列表尺寸与目标尺寸不一致时（如 48px 大图标），取 HICON 后按目标尺寸平滑缩放。
	HICON icon = ImageList_GetIcon(list, iconIndex, ILD_TRANSPARENT);
	if (icon)
	{
		DrawIconAt(dc, entry.path, icon, x, y, px);
		DestroyIcon(icon);
	}
}

// 链接/快捷方式徽标素材：36x36 原尺寸，逐像素取自 png\win.png 里资源管理器自己画的那枚徽标
// （200% DPI 截图，面板 36px 正好等于超大图标 256 档的 36px 徽标尺寸）。
// 关键点：这张是"大图"，所有档位都只做降采样，永远不再从小往大放 —— 之前 13px 素材
// 放到 96 档 19px 是放大，所以糊；资源管理器同一位置的箭头边缘是硬的。
static const int kBadgeSrc = 36;
static const uint32_t kBadgePixels[kBadgeSrc * kBadgeSrc] = {
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE6EAF0u, 0xFF5C83B5u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF3A69A6u, 0xFF819EC4u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE6EAF0u, 0xFF5980B3u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF3A68A5u, 0xFF819EC4u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE5E9EFu, 0xFF577EB1u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF3968A4u, 0xFF809DC3u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE6EAF0u, 0xFF5B81B3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF3967A3u, 0xFF809DC2u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF587FB1u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF3867A3u, 0xFF7F9DC2u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE5E9EFu, 0xFF567CAFu, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF3866A2u, 0xFF7F9CC1u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFD5DDE8u, 0xFF3967A2u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF3766A1u, 0xFF7E9BC1u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE2E7EEu, 0xFF547BADu, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF3765A0u, 0xFF7E9BC0u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE5EAEFu, 0xFF547BACu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF37659Fu, 0xFF7E9BBFu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE5EAEFu, 0xFF5A80AFu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF7D9ABFu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE2E7EDu, 0xFF537AABu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36659Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF36649Eu, 0xFF7D9ABEu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFE5EAEFu, 0xFF537AABu, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36649Du, 0xFF36639Du, 0xFF36639Du, 0xFF36639Du, 0xFF36639Du, 0xFF36639Du, 0xFF7D99BEu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF597FADu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35629Cu, 0xFF35629Cu, 0xFF7C99BDu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF839EC0u, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35639Cu, 0xFF35629Cu, 0xFF35629Cu, 0xFF35629Cu, 0xFF7C98BCu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFDCE2EAu, 0xFF3A669Du, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF416CA1u, 0xFF456FA3u, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34629Bu, 0xFF34619Bu, 0xFF7C98BCu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF90A8C6u, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF34629Au, 0xFF4670A2u, 0xFFD1D9E4u, 0xFFDBE1E8u, 0xFF4D75A6u, 0xFF34629Au, 0xFF34629Au, 0xFF34619Au, 0xFF34619Au, 0xFF7C98BBu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF4871A3u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF436DA0u, 0xFFD1D9E4u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFDAE0E8u, 0xFF4A72A4u, 0xFF346199u, 0xFF346199u, 0xFF346199u, 0xFF7B97BAu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFDEE4EBu, 0xFF37649Au, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF336198u, 0xFF436DA0u, 0xFFD3DCE5u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFD9DFE7u, 0xFF4770A2u, 0xFF336198u, 0xFF336098u, 0xFF7B97BAu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFCFD8E4u, 0xFF356199u, 0xFF336098u, 0xFF336098u, 0xFF336098u, 0xFF336098u, 0xFF336098u, 0xFF336098u, 0xFF336097u, 0xFF336097u, 0xFF336097u, 0xFF336097u, 0xFF456EA0u, 0xFFD0D9E3u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFD9DFE7u, 0xFF4C73A3u, 0xFF336097u, 0xFF7B97B9u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFC7D2E0u, 0xFF326098u, 0xFF326098u, 0xFF326098u, 0xFF326098u, 0xFF326098u, 0xFF326098u, 0xFF326097u, 0xFF326097u, 0xFF326097u, 0xFF326097u, 0xFF426C9Eu, 0xFFD0D9E3u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFD8DEE6u, 0xFF4971A1u, 0xFF7A96B8u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFD2DBE5u, 0xFF346198u, 0xFF325F97u, 0xFF325F97u, 0xFF325F97u, 0xFF325F97u, 0xFF325F97u, 0xFF325F97u, 0xFF325F97u, 0xFF325F96u, 0xFF3E689Cu, 0xFFD3DBE4u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFD7DDE5u, 0xFF8EA5C2u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF376399u, 0xFF315F96u, 0xFF315F96u, 0xFF315F96u, 0xFF315F96u, 0xFF315F96u, 0xFF315F96u, 0xFF315F96u, 0xFF336097u, 0xFFB0C0D4u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF577BA8u, 0xFF315E95u, 0xFF315E95u, 0xFF315E95u, 0xFF315E95u, 0xFF315E95u, 0xFF315E95u, 0xFF315E95u, 0xFF6082ACu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFA9BBD0u, 0xFF315E94u, 0xFF315E94u, 0xFF315E94u, 0xFF315E94u, 0xFF315E94u, 0xFF315E94u, 0xFF315E94u, 0xFFA4B7CDu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF466E9Fu, 0xFF305D94u, 0xFF305D94u, 0xFF305D94u, 0xFF305D94u, 0xFF305D94u, 0xFF305D94u, 0xFFCFD8E2u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFB2C1D4u, 0xFF315D93u, 0xFF305D93u, 0xFF305D93u, 0xFF305D93u, 0xFF305D93u, 0xFF305D93u, 0xFFE1E5EBu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF7491B4u, 0xFF305C92u, 0xFF305C92u, 0xFF305C92u, 0xFF305C92u, 0xFF305C92u, 0xFFCED6E1u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF5478A4u, 0xFF2F5B91u, 0xFF2F5B91u, 0xFF2F5B91u, 0xFF2F5B91u, 0xFFA6B7CDu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFF6887ADu, 0xFF305C91u, 0xFF2F5B91u, 0xFF2F5B91u, 0xFF6283AAu, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFABBBCFu, 0xFF466D9Cu, 0xFF2E5B90u, 0xFF305C91u, 0xFFAEBDD0u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFC5D0DCu, 0xFF9DB0C7u, 0xFFB5C2D3u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
	0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u, 0xFFF7F7F7u,
};

// 徽标尺寸，全部按 win 截图实测（板宽 / 图标画布）：
// 32px 图标 13px（13/32 = 0.406）、大图标 96px 上 18px（18/96 = 0.1875）、超大 256px 上 36px（36/256 = 0.1406）。
// 素材本身就是 36px，上表所有档位都 <= 36，所以永远只降采样，绝不再"从小放大"。
static int BadgeSize(int px)
{
	if (px <= S(32))
	{
		int tiny = (int)(px * 0.406 + 0.5);
		if (tiny < 1) tiny = 1;
		return tiny;
	}
	double ratio = px <= S(96) ? 0.1875 : 0.1406;
	int size = (int)(px * ratio + 0.5);
	if (size < 1) size = 1;
	// 中图标（48）在壳里仍是拿 32 档那枚 13px 贴的，别按 0.1875 缩成 9px。
	if (px <= S(48) && size < S(13)) size = S(13);
	if (size > kBadgeSrc) size = kBadgeSrc;   // 素材上限，超过就按 1:1 贴，不再插值放大
	if (size > px) size = px;
	return size;
}

// 正宗素材：shell32.dll 第 263 号图标（RT_ICON），16/32/48/96/256 五帧都在，
// 256 帧就是资源管理器画叠加时用的那张高清画稿（白卡 + 蓝钩形箭头，卡面 224x224、占 0.875）。
// 运行时取一次 256 帧、裁掉四周透明外边距，之后所有档位都从它做面积平均降采样 ——
// 只降不升，所以 96 档也是硬的。
static const int kOverlayIconIndex = 263;

struct OverlayArt
{
	bool ready = false;
	int width = 0;
	int height = 0;
	std::vector<uint32_t> pixels;   // 预乘 BGRA，已裁到卡片外框
};

static const OverlayArt& ShellOverlayArt()
{
	static OverlayArt art;
	static bool attempted = false;
	if (attempted) return art;
	attempted = true;

	wchar_t path[MAX_PATH]{};
	UINT length = GetSystemDirectoryW(path, MAX_PATH);
	if (!length || length >= MAX_PATH) return art;
	wcscat_s(path, L"\\shell32.dll");

	HICON icon = nullptr;
	UINT id = 0;
	if (PrivateExtractIconsW(path, kOverlayIconIndex, 256, 256, &icon, &id, 1, 0) != 1) return art;
	if (!icon) return art;

	IconBitmap source;
	bool ok = ReadIconPixels(icon, source);
	DestroyIcon(icon);
	if (!ok || source.width < 16 || source.height < 16) return art;

	int left = source.width;
	int top = source.height;
	int right = -1;
	int bottom = -1;
	for (int y = 0; y < source.height; ++y)
		for (int x = 0; x < source.width; ++x)
			if (source.pixels[(size_t)y * source.width + x] >> 24)
			{
				if (x < left) left = x;
				if (x > right) right = x;
				if (y < top) top = y;
				if (y > bottom) bottom = y;
			}
	if (right < left || bottom < top) return art;

	art.width = right - left + 1;
	art.height = bottom - top + 1;
	art.pixels.resize((size_t)art.width * art.height);
	for (int y = 0; y < art.height; ++y)
		memcpy(&art.pixels[(size_t)y * art.width],
			&source.pixels[(size_t)(top + y) * source.width + left],
			(size_t)art.width * sizeof(uint32_t));
	art.ready = true;
	return art;
}

static std::vector<uint32_t> ScaleBadge(int size)
{
	const OverlayArt& art = ShellOverlayArt();
	if (art.ready) return ResampleSquare(art.pixels.data(), art.width, art.height, size);
	// 极端兜底：拿不到 shell32 #263 时退回内嵌的 36px 截图素材，不至于没有徽标。
	return ResampleSquare(kBadgePixels, kBadgeSrc, kBadgeSrc, size);
}

static HBITMAP BadgeBitmap(int size)
{
	static std::unordered_map<int, HBITMAP> bitmaps;

	auto found = bitmaps.find(size);
	if (found != bitmaps.end()) return found->second;

	std::vector<uint32_t> scaled = ScaleBadge(size);
	HBITMAP bitmap = CreateArgbDib(scaled, size);
	if (!bitmap) return nullptr;

	if (bitmaps.size() > 64)
	{
		for (auto& item : bitmaps)
			if (item.second) DeleteObject(item.second);
		bitmaps.clear();
	}
	bitmaps[size] = bitmap;
	return bitmap;
}

// 壳在部分尺寸上已经把箭头烘进图标了（实测：32px 的 junction 与 .lnk 都带箭头；
// 16px 只有 .lnk 带、junction 不带）。已经烘过的不再补画，否则左下角重影。
static bool ShellBakedBadge(const Entry& entry, int px)
{
	if (px >= S(24) && px <= S(40)) return true;          // 32px 图标：壳已烘入
	if (px <= S(20) && !entry.link) return true;          // 16px 快捷方式：壳已烘入
	return false;
}

// 补画徽标：尺寸与位置按实测比例走（内缩 0.026，左下角对齐）。
static void DrawLinkOverlay(HDC dc, const Entry& entry, int px, RECT box)
{
	if (ShellBakedBadge(entry, px)) return;

	int x = box.left + ((box.right - box.left) - px) / 2;
	int y = box.top + ((box.bottom - box.top) - px) / 2;

	// 所有档位统一：从 shell32 #263 的 256 帧降采样到目标尺寸，板宽比例按 win 实测。
	int badge = BadgeSize(px);
	HBITMAP bitmap = BadgeBitmap(badge);
	if (!bitmap) return;

	// 徽标距图标左边/下边各留约 2.6%（截图量出来的内缩）。
	int inset = (int)(px * 0.026 + 0.5);

	// 原版素材自带白卡和描边，直接 AlphaBlend 上去，不再垫白底（垫了会多出一圈方角）。

	HDC source = CreateCompatibleDC(dc);
	if (!source) return;
	HGDIOBJ old = SelectObject(source, bitmap);
	BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
	AlphaBlend(dc, x + inset, y + px - badge - inset, badge, badge, source, 0, 0, badge, badge, blend);
	SelectObject(source, old);
	DeleteDC(source);
}


// 要不要贴链接徽标：junction/符号链接，以及 .lnk 快捷方式（资源管理器两种都画箭头）。
static bool WantsLinkBadge(const Entry& entry)
{
	if (entry.link) return true;
	return !entry.isDir && ExtensionOf(entry.name) == L".lnk";
}

static void DrawShellIcon(HDC dc, const Entry& entry, int px, RECT box)
{
	DrawShellIconCore(dc, entry, px, box);
	if (WantsLinkBadge(entry)) DrawLinkOverlay(dc, entry, px, box);
}

// 缩略图/系统图都是"一张图"，链接箭头得单独补画，所以这里单独开一个入口给别的绘制点用。
void DrawEntryIconOverlay(HDC dc, const Entry& entry, int px, RECT box)
{
	if (WantsLinkBadge(entry)) DrawLinkOverlay(dc, entry, px, box);
}

static HDC ThumbMemoryDc(HDC dc)
{
	// 缩略图绘制每帧几十次；复用同一个兼容 DC，避免 Create/DeleteDC 抖动。
	static HDC memory = nullptr;
	if (!memory) memory = CreateCompatibleDC(dc);
	return memory;
}

static void DrawThumb(HDC dc, const Thumb& thumb, RECT box, bool allowUpscale)
{
	BITMAP info{};
	GetObjectW(thumb.bitmap, sizeof(info), &info);
	if (info.bmWidth <= 0 || info.bmHeight <= 0) return;

	int boxW = box.right - box.left;
	int boxH = box.bottom - box.top;
	if (boxW <= 0 || boxH <= 0) return;

	int bitmapW = (int)info.bmWidth;
	int bitmapH = (int)info.bmHeight;
	int sourceX = thumb.contentX;
	int sourceY = thumb.contentY;
	int sourceW = thumb.contentW > 0 ? thumb.contentW : bitmapW;
	int sourceH = thumb.contentH > 0 ? thumb.contentH : bitmapH;
	sourceX = (std::max)(0, (std::min)(sourceX, bitmapW - 1));
	sourceY = (std::max)(0, (std::min)(sourceY, bitmapH - 1));
	sourceW = (std::max)(1, (std::min)(sourceW, bitmapW - sourceX));
	sourceH = (std::max)(1, (std::min)(sourceH, bitmapH - sourceY));

	// 默认不放大：32px 图标在 256px 画布中仍按 32px 显示；图片缩略图只按目标框缩小。
	// 但"真缩略图比目标尺寸小"（系统缓存里只有 96 的旧图）时必须放大填满格子，
	// 否则同一排里会混进一个明显小一号的图，看着像视图没生效。
	int width = sourceW;
	int height = sourceH;
	if (width > boxW || height > boxH || (allowUpscale && (width < boxW || height < boxH)))
	{
		double scaleX = (double)boxW / (double)sourceW;
		double scaleY = (double)boxH / (double)sourceH;
		double scale = scaleX < scaleY ? scaleX : scaleY;
		width = (int)(sourceW * scale + 0.5);
		height = (int)(sourceH * scale + 0.5);
	}
	if (width <= 0) width = 1;
	if (height <= 0) height = 1;

	int left = box.left + (boxW - width) / 2;
	int top = box.top + (boxH - height) / 2;

	HDC memory = ThumbMemoryDc(dc);
	if (!memory) return;
	HGDIOBJ old = SelectObject(memory, thumb.bitmap);
	BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
	SetStretchBltMode(dc, HALFTONE);
	AlphaBlend(dc, left, top, width, height, memory, sourceX, sourceY, sourceW, sourceH, blend);
	SelectObject(memory, old);
}

static bool ThumbTooSmallForIcon(const Thumb& thumb, int iconSize)
{
	int width = thumb.contentW > 0 ? thumb.contentW : 0;
	int height = thumb.contentH > 0 ? thumb.contentH : 0;
	return width > 0 && height > 0 && width * 2 < iconSize && height * 2 < iconSize;
}

static RECT ListIconVisualRect(int visibleIndex)
{
	RECT item = ItemRect(visibleIndex);
	int icon = IconPx();
	int left = item.left + S(8);
	int top = item.top + ((item.bottom - item.top) - icon) / 2;
	return RECT{ left, top, left + icon, top + icon };
}

static RECT ListNameVisualRect(int visibleIndex)
{
	RECT item = ItemRect(visibleIndex);
	int left = item.left + S(30);
	int right = item.right - S(8);
	if (g.view == ViewDetails)
	{
		DetailsLayout layout = GetDetailsLayout();
		left = layout.left[DetailsName];
		right = layout.right[DetailsName] - S(8);
	}
	if (right <= left) return RECT{ left, item.top, left, item.top };

	HDC dc = g.hwnd ? GetDC(g.hwnd) : nullptr;
	if (!dc) return RECT{ left, item.top, right, item.bottom };
	int fontHeight = RowH();
	{
		HGDIOBJ oldFont = SelectObject(dc, g.fontUi);
		TEXTMETRICW metrics{};
		if (GetTextMetricsW(dc, &metrics)) fontHeight = metrics.tmHeight;
		SelectObject(dc, oldFont);
	}

	const std::wstring& label = ListEntryLabel(g.entries[g.visible[visibleIndex]]);
	SIZE size{};
	{
		HGDIOBJ oldFont = SelectObject(dc, g.fontUi);
		GetTextExtentPoint32W(dc, label.c_str(), (int)label.size(), &size);
		SelectObject(dc, oldFont);
	}
	ReleaseDC(g.hwnd, dc);

	int width = std::min((int)size.cx, right - left);
	int height = std::min(fontHeight, (int)(item.bottom - item.top));
	if (width < 1) width = 1;
	if (height < 1) height = 1;
	int top = item.top + ((item.bottom - item.top) - height) / 2;
	return RECT{ left, top, left + width, top + height };
}

bool HitListItemContent(int visibleIndex, POINT pt)
{
	if (PointInRect(ListIconVisualRect(visibleIndex), pt)) return true;
	return PointInRect(ListNameVisualRect(visibleIndex), pt);
}

bool HitListItemContent(int visibleIndex, const RECT& rect)
{
	RECT hit{};
	RECT icon = ListIconVisualRect(visibleIndex);
	if (IntersectRect(&hit, &icon, &rect)) return true;
	RECT name = ListNameVisualRect(visibleIndex);
	return IntersectRect(&hit, &name, &rect) != FALSE;
}

static void DrawSortArrow(HDC dc, int centerX, int top, int bottom, bool ascending)
{
	int half = S(4);
	int cy = (top + bottom) / 2;
	POINT points[3];
	if (ascending)
	{
		points[0] = POINT{ centerX - half, cy + S(2) };
		points[1] = POINT{ centerX + half, cy + S(2) };
		points[2] = POINT{ centerX, cy - S(3) };
	}
	else
	{
		points[0] = POINT{ centerX - half, cy - S(2) };
		points[1] = POINT{ centerX + half, cy - S(2) };
		points[2] = POINT{ centerX, cy + S(3) };
	}
	HBRUSH brush = CreateSolidBrush(g.cText);
	HGDIOBJ oldBrush = SelectObject(dc, brush);
	HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
	Polygon(dc, points, 3);
	SelectObject(dc, oldPen);
	SelectObject(dc, oldBrush);
	DeleteObject(brush);
}

void DrawList(HDC dc)
{
	RECT list = ListRect();
	Fill(dc, list, g.cSurface);

	int saved = SaveDC(dc);
	IntersectClipRect(dc, list.left, list.top, list.right, list.bottom);

	DetailsLayout details{};
	if (g.view == ViewDetails && !DrivesView())
	{
		details = GetDetailsLayout();
		RECT header{ list.left, list.top, list.right, list.top + HeaderH() };
		Fill(dc, header, g.cChrome);
		Line(dc, header.left, header.bottom - 1, header.right, header.bottom - 1, g.cBorder);

		for (int column = DetailsSize; column < DetailsColumnCount; ++column)
		{
			if (!details.visible[column]) continue;
			int x = details.left[column];
			if (g.detailsReordering && g.detailsDragColumn == column)
				Fill(dc, RECT{ x, header.top, details.right[column], header.bottom }, g.cHover);
			Line(dc, x, header.top + S(4), x, header.bottom - S(4), g.cBorder);
		}

		RECT nameHeader{ list.left + S(10), header.top, details.right[DetailsName] - S(20), header.bottom };
		Text(dc, L"名称", nameHeader, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER);
		if (g.sortColumn == DetailsName)
			DrawSortArrow(dc, details.right[DetailsName] - S(12), header.top, header.bottom, g.sortAscending);

		if (details.visible[DetailsSize])
		{
			RECT sizeHeader{ details.left[DetailsSize] + S(16), header.top, details.right[DetailsSize] - S(8), header.bottom };
			Text(dc, L"大小", sizeHeader, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
			if (g.sortColumn == DetailsSize)
				DrawSortArrow(dc, details.left[DetailsSize] + S(10), header.top, header.bottom, g.sortAscending);
		}
		if (details.visible[DetailsDate])
		{
			RECT dateHeader{ details.left[DetailsDate] + S(8), header.top, details.right[DetailsDate] - S(18), header.bottom };
			Text(dc, L"修改日期", dateHeader, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			if (g.sortColumn == DetailsDate)
				DrawSortArrow(dc, details.right[DetailsDate] - S(11), header.top, header.bottom, g.sortAscending);
		}
		if (details.visible[DetailsResolution])
		{
			RECT resHeader{ details.left[DetailsResolution] + S(8), header.top, details.right[DetailsResolution] - S(18), header.bottom };
			Text(dc, L"分辨率", resHeader, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			if (g.sortColumn == DetailsResolution)
				DrawSortArrow(dc, details.right[DetailsResolution] - S(11), header.top, header.bottom, g.sortAscending);
		}
		if (details.visible[DetailsDuration])
		{
			RECT durHeader{ details.left[DetailsDuration] + S(8), header.top, details.right[DetailsDuration] - S(18), header.bottom };
			Text(dc, L"时长", durHeader, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			if (g.sortColumn == DetailsDuration)
				DrawSortArrow(dc, details.right[DetailsDuration] - S(11), header.top, header.bottom, g.sortAscending);
		}

		if (g.detailsReordering && g.detailsDropSlot >= 0)
		{
			int x = -1;
			for (int i = g.detailsDropSlot; i < 4; ++i)
			{
				int column = g.detailsOrder[i];
				if (!details.visible[column]) continue;
				x = details.left[column];
				break;
			}
			if (x < 0)
			{
				for (int i = 3; i >= 0; --i)
				{
					int column = g.detailsOrder[i];
					if (!details.visible[column]) continue;
					x = details.right[column];
					break;
				}
			}
			if (x >= 0) Fill(dc, RECT{ x - S(1), header.top, x + S(1), header.bottom }, g.cAccent);
		}
	}

	int iconSize = IconPx();
	int count = (int)g.visible.size();
	int firstVisible = 0;
	if (IconViewMode())
	{
		int columns = IconColumns();
		int rows = count > 0 ? (count + columns - 1) / columns : 0;
		if (!g.iconLabelRowsValid || (int)g.iconRowTops.size() <= rows)
			EnsureIconRowHeights(dc);
		if (rows > 0 && (int)g.iconRowTops.size() > rows)
		{
			int threshold = g.scrollY + HeaderH() - S(6);
			if (threshold < 0) threshold = 0;
			auto it = std::upper_bound(g.iconRowTops.begin(), g.iconRowTops.end(), threshold);
			int row = (int)(it - g.iconRowTops.begin()) - 1;
			if (row < 0) row = 0;
			firstVisible = row * columns;
		}
	}
	else if (DrivesView())
	{
		int columns = DriveColumns();
		int row = g.scrollY > 0 ? g.scrollY / DriveTileH() : 0;
		firstVisible = row * columns;
	}
	else
	{
		firstVisible = std::max(0, g.scrollY / RowH());
	}
	if (firstVisible >= count) firstVisible = count > 0 ? count - 1 : 0;
	int listBottom = list.bottom - (HScrollVisible() ? ListScrollH() : 0);
	for (int vi = firstVisible; vi < count; ++vi)
	{
		int ei = g.visible[vi];
		RECT item = ItemRect(vi);
		if (g.view == ViewList && !DrivesView())
		{
			if (item.right <= list.left || item.left >= list.right) continue;
			if (item.bottom <= list.top || item.top >= listBottom) continue;
		}
		else
		{
			if (item.bottom < list.top + HeaderH()) continue;
			if (item.top > list.bottom) break;
		}

		Entry& entry = g.entries[ei];
		bool selected = IsSelected(ei);
		bool hover = g.hoverItem == vi && !selected;
		bool dropTarget = g.dropItem == ei;

		if (IconViewMode())
		{
			RECT box{ item.left + S(3), item.top + S(3), item.right - S(3), item.bottom - S(3) };
			if (dropTarget) RoundFill(dc, box, S(5), Mix(g.cSurface, g.cAccent, 24));
			if (selected) RoundFill(dc, box, S(5), g.cSelect);
			else if (hover) RoundFill(dc, box, S(5), Mix(g.cSurface, g.cHover, 55));
			if (dropTarget) RoundFrame(dc, box, S(5), g.cAccent, S(1));

			RECT iconBox{ item.left, item.top + S(6), item.right, item.top + S(6) + iconSize };
			// 所有条目都优先使用 Shell 图像：文件夹/图片是缩略图，其他文件是居中图标。
			HBITMAP thumb = nullptr;
			// 绘制用旧预览顶着，新图回来会就地替换，避免中间闪一次回退小图标。
			Thumb* cached = FindThumbAny(entry.path, iconSize);
			if (!cached && !ThumbPending(entry.path, iconSize) && !ThumbFailed(entry.path, iconSize))
			{
				// 首帧同步探测系统缩略图缓存：命中就立刻上屏真图，不先闪图标。
				// 每条目每视图只试一次，有总次数和单次耗时预算（见 SyncCachedThumb）。
				uint64_t stamp = entry.size ^ ((uint64_t)entry.mtime.dwLowDateTime << 32) ^
					entry.mtime.dwHighDateTime;
				if (SyncCachedThumb(entry.path, iconSize, stamp))
					cached = FindThumbAny(entry.path, iconSize);
			}
			if (cached) thumb = cached->bitmap;
			// Shell 对 zip 等类型可能只返回 16px 的图标缩略图；缩略图按原尺寸绘制，
			// 在 48px 中图标里会显得过小。非图片条目的缩略图小于目标一半时改走图标路径。
			bool useThumb = thumb && (!ThumbTooSmallForIcon(*cached, iconSize) || IsImageFile(entry.name));

			// 图标回退的图是壳按 SIIGBF_BIGGERSIZEOK 给的，很多时候只有 48px
			// （.lnk / 文件夹在 96 视图里就是这种），再按原尺寸画出来，
			// 整格看着就和"中图标"一样大。这种一律改交给 DrawShellIcon：
			// 那边会用 Jumbo 列表取真 256 再缩到目标尺寸。
			if (useThumb && cached->iconFallback && !IsImageFile(entry.name))
			{
				int longest = cached->contentW > cached->contentH ? cached->contentW : cached->contentH;
				if (longest < iconSize) useThumb = false;
			}
			if (useThumb)
			{
				// 真缩略图（非图标回退）比格子小时按格子放大，别让大图标视图里出现"小一号"的图；
				// 图标回退的那张不放大，免得 32px 图标被拉满整格。
				DrawThumb(dc, *cached, iconBox, !cached->iconFallback);
				// 链接走的是缩略图这条路（文件夹在图标视图里给的是内容预览），箭头要单独补。
				DrawEntryIconOverlay(dc, entry, iconSize, iconBox);
			}
			else DrawShellIcon(dc, entry, iconSize, iconBox);

			RECT name = NameRect(vi);
			if (SearchView()) DrawSearchIconLabel(dc, entry, name);
			else DrawIconLabel(dc, ListEntryLabel(entry), name);
		}
		else if (DrivesView())
		{
			// 驱动器平铺行（照 Windows"此电脑"的样子）：
			// 48px 盘符图标在左，右侧上排名称、中排容量条、下排"可用 X，共 Y"。
			// 只是这一页的行样式，和"查看"视图无关。
			RECT box{ item.left + S(2), item.top + S(1), item.right - S(2), item.bottom - S(1) };
			if (selected) RoundFill(dc, box, S(4), g.cSelect);
			else if (hover) RoundFill(dc, box, S(4), Mix(g.cSurface, g.cHover, 55));

			int driveIcon = S(48);
			RECT iconBox{ item.left + S(12), item.top + (RowH() - driveIcon) / 2,
				item.left + S(12) + driveIcon, item.top + (RowH() - driveIcon) / 2 + driveIcon };
			DrawShellIcon(dc, entry, driveIcon, iconBox);

			int left = iconBox.right + S(12);
			int right = item.right - S(16);
			if (right <= left + S(80)) right = left + S(80);

			// 上排：盘符名称
			RECT nameRect{ left, item.top + S(8), right, item.top + S(8) + S(20) };
			Text(dc, entry.display.empty() ? entry.name : entry.display, nameRect, g.cText,
				g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

			if (entry.totalBytes > 0)
			{
				// 和资源管理器一样：已用=蓝，未用=白，16px 高的方头条。
				// 蓝色写死，不跟系统强调色：系统强调色可能是灰/白，那样条就"没有蓝色"。
				// 两端必须是方角：圆头在 99%~99.9% 时会让人分不清"满"还是"差一点"。
				int barH = S(16);
				int barW = right - left;
				if (barW > S(250)) barW = S(250);
				RECT track{ left, nameRect.bottom + S(2), left + barW, nameRect.bottom + S(2) + barH };
				COLORREF restColor = g.dark ? RGB(255, 255, 255) : RGB(228, 228, 228);
				Fill(dc, track, restColor);

				double used = 1.0 - (double)entry.freeBytes / (double)entry.totalBytes;
				if (used < 0) used = 0;
				if (used > 1) used = 1;
				int filled = (int)((double)barW * used);
				if (filled > 0)
				{
					// 方头条不需要圆头兜底，留 2px 就足够看得出来是"未满"。
					if (filled < S(2)) filled = S(2);
					RECT fill = track;
					fill.right = track.left + filled;
					COLORREF bar = used >= 0.9 ? RGB(200, 48, 48) : RGB(0, 120, 212);
					Fill(dc, fill, bar);
				}

				wchar_t text[96] = {};
				swprintf_s(text, L"可用 %s，共 %s", FormatSize(entry.freeBytes).c_str(),
					FormatSize(entry.totalBytes).c_str());
				RECT info{ left, track.bottom + S(2), right, item.bottom - S(2) };
				Text(dc, text, info, g.cText, g.fontUi,
					DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			}
			else
			{
				// 读不到容量（网络盘、空仓）：直接"可用 —"，不画半截进度条。
				RECT info{ left, nameRect.bottom + S(4), right, item.bottom - S(4) };
				Text(dc, L"可用 —", info, g.cText, g.fontUi,
					DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			}
		}
		else
		{
			if (dropTarget) Fill(dc, item, Mix(g.cSurface, g.cAccent, 24));
			if (selected) Fill(dc, item, g.cSelect);
			else if (hover) Fill(dc, item, Mix(g.cSurface, g.cHover, 50));
			if (dropTarget) Frame(dc, item, g.cAccent);

			RECT iconBox{ item.left + S(8), item.top, item.left + S(8) + iconSize, item.bottom };
			DrawShellIcon(dc, entry, iconSize, iconBox);

			RECT name{ item.left + S(30), item.top, item.right - S(8), item.bottom };
			if (g.view == ViewDetails) name.right = details.right[DetailsName] - S(8);
			if (SearchView())
			{
				// 搜索结果两行：上面是名称，下面是它所在的路径（灰色、省略尾）。
				int mid = item.top + (item.bottom - item.top) / 2;
				RECT nameLine{ name.left, item.top, name.right, mid + S(1) };
				RECT pathLine{ name.left, mid - S(1), name.right, item.bottom };
				Text(dc, ListEntryLabel(entry), nameLine, g.cText, g.fontUi,
					DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
				Text(dc, SearchEntryPath(entry), pathLine, g.cDim, g.fontUi,
					DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			}
			else
			{
				Text(dc, ListEntryLabel(entry), name, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
			}

			if (g.view == ViewDetails)
			{
				if (details.visible[DetailsSize] && !entry.isDir)
				{
					RECT sizeRect{ details.left[DetailsSize], item.top, details.right[DetailsSize] - S(8), item.bottom };
					Text(dc, FormatSize(entry.size), sizeRect, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
				}
				if (details.visible[DetailsDate])
				{
					RECT dateRect{ details.left[DetailsDate] + S(8), item.top, details.right[DetailsDate] - S(4), item.bottom };
					Text(dc, FormatTime(entry.mtime), dateRect, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
				}
				if (details.visible[DetailsResolution] && !entry.isDir && IsImageFile(entry.name))
				{
					if (entry.imageW < 0)
					{
						// 禁止在 WM_PAINT 里打开属性存储/WIC：这里只排队，
						// 由后台线程读取尺寸，结果到达后只刷新该行。
						if (!DimensionPending(entry.path)) RequestDimension(entry.path);
					}
					if (entry.imageW > 0 && entry.imageH > 0)
					{
						wchar_t buffer[32] = {};
						swprintf_s(buffer, L"%d × %d", entry.imageW, entry.imageH);
						RECT resRect{ details.left[DetailsResolution] + S(8), item.top, details.right[DetailsResolution] - S(8), item.bottom };
						Text(dc, buffer, resRect, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
					}
				}
				if (details.visible[DetailsDuration] && !entry.isDir && IsVideoFile(entry.name))
				{
					// 时长和分辨率同一条后台请求：WM_PAINT 里只排队，不碰属性存储。
					if (entry.durationSec < 0 && !DimensionPending(entry.path)) RequestDimension(entry.path);
					if (entry.durationSec >= 0)
					{
						RECT durRect{ details.left[DetailsDuration] + S(8), item.top, details.right[DetailsDuration] - S(8), item.bottom };
						Text(dc, FormatDuration(entry.durationSec), durRect, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
					}
				}
			}
		}

		if (ListIsCutEntry(entry)) FillAlpha(dc, item, g.cSurface, 145);
	}

	if (g.visible.empty())
	{
		// 扫描还没回来时一个字都不许说"为空"：后退/前进到一个没访问过的目录，
		// 列表先是空的（没有快照），这时写"此文件夹为空"等于告诉用户"没跳过来"，
		// 用户就会再点一下——这正是"退回要按两次"看起来的样子。
		std::wstring message;
		if (!g.filter.empty())
			message = g.scanning ? L"正在搜索…" : L"没有匹配项";
		else
			message = g.scanning ? L"正在打开…" : L"此文件夹为空";
		Text(dc, message, list, g.cDim, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	}

	if (g.marqueeActive)
	{
		RECT box{};
		if (IntersectRect(&box, &g.marqueeRect, &list) && box.right > box.left && box.bottom > box.top)
		{
			FillAlpha(dc, box, g.cAccent, 30);
			Frame(dc, box, g.cAccent);
		}
	}

	if (ScrollVisible())
	{
		RECT track = ScrollTrack();
		Fill(dc, track, Mix(g.cSurface, g.cBorder, 35));
		RECT thumb = ScrollThumb();
		COLORREF color = (g.hoverScrollbar || g.scrollbarGrab) ? Mix(g.cDim, g.cAccent, 30) : Mix(g.cSurface, g.cDim, 55);
		RoundFill(dc, RECT{ thumb.left + S(1), thumb.top + S(1), thumb.right - S(1), thumb.bottom - S(1) }, S(3), color);
	}
	if (HScrollVisible())
	{
		RECT track = HScrollTrack();
		Fill(dc, track, Mix(g.cSurface, g.cBorder, 35));
		RECT thumb = HScrollThumb();
		COLORREF color = (g.hoverHScrollbar || g.hScrollbarGrab) ? Mix(g.cDim, g.cAccent, 30) : Mix(g.cSurface, g.cDim, 55);
		RoundFill(dc, RECT{ thumb.left + S(1), thumb.top + S(1), thumb.right - S(1), thumb.bottom - S(1) }, S(3), color);
	}

	RestoreDC(dc, saved);
}

