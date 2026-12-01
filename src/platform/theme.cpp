#include "platform/platform.h"
#include "core/model.h"

static bool ReadSystemDword(const wchar_t* subKey, const wchar_t* name, DWORD& value)
{
	DWORD size = sizeof(value);
	return RegGetValueW(HKEY_CURRENT_USER, subKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS;
}

static bool SystemUsesDarkTheme()
{
	DWORD value = 1;
	if (ReadSystemDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", value))
		return value == 0;
	return false;
}

static bool SystemAccentColor(COLORREF& color)
{
	DWORD value = 0;
	if (!ReadSystemDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", value)) return false;
	if (value == 0) return false;
	color = RGB(value & 0xFF, (value >> 8) & 0xFF, (value >> 16) & 0xFF);
	return true;
}

void ApplyTheme()
{
	g.dark = g.themeMode == 1 || (g.themeMode == 2 && SystemUsesDarkTheme());

	if (g.dark)
	{
		g.cBg = RGB(30, 31, 34);
		g.cSurface = RGB(39, 40, 44);
		g.cChrome = RGB(45, 46, 50);
		g.cHover = RGB(58, 60, 65);
		g.cBorder = RGB(66, 68, 74);
		g.cText = RGB(232, 233, 236);
		g.cDim = RGB(150, 153, 160);
		g.cAccent = RGB(72, 142, 255);
		g.cDanger = RGB(232, 92, 96);
	}
	else
	{
		g.cBg = RGB(247, 248, 250);
		g.cSurface = RGB(255, 255, 255);
		g.cChrome = RGB(241, 243, 245);
		g.cHover = RGB(230, 234, 239);
		g.cBorder = RGB(218, 223, 230);
		g.cText = RGB(31, 35, 40);
		g.cDim = RGB(105, 113, 124);
		g.cAccent = RGB(47, 124, 246);
		g.cDanger = RGB(229, 72, 77);
	}

	COLORREF accent = 0;
	if (SystemAccentColor(accent))
		g.cAccent = g.dark ? Mix(accent, RGB(255, 255, 255), 32) : Mix(accent, RGB(255, 255, 255), 8);

	g.cSelect = Mix(g.cSurface, g.cAccent, g.dark ? 32 : 20);
	// 文本编辑选区跟随 Windows 系统高亮色；列表选择仍用上面的灰色。
	g.cEditSelect = GetSysColor(COLOR_HIGHLIGHT);
	g.cEditSelectText = GetSysColor(COLOR_HIGHLIGHTTEXT);

	// 让 DWM 画的窗口边框跟主题一致；深色下不设会留一圈系统白边
	typedef HRESULT(WINAPI* DwmSetWindowAttributeFn)(HWND, DWORD, LPCVOID, DWORD);
	HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
	if (dwm)
	{
		auto setAttribute = (DwmSetWindowAttributeFn)GetProcAddress(dwm, "DwmSetWindowAttribute");
		if (setAttribute && g.hwnd)
		{
			BOOL dark = g.dark ? TRUE : FALSE;
			if (FAILED(setAttribute(g.hwnd, 20, &dark, sizeof(dark))))
				setAttribute(g.hwnd, 19, &dark, sizeof(dark));

			COLORREF border = g.cBg;
			setAttribute(g.hwnd, 34, &border, sizeof(border));

			// 固定「不圆角」：Win11 在最大化/还原时会重新计算圆角偏好并重绘边框，
			// 事件里改这个值就是那次多出来的闪。
			int corners = 1; // DWMWCP_DONOTROUND
			setAttribute(g.hwnd, 33, &corners, sizeof(corners));
		}
		FreeLibrary(dwm);
	}
}

static HFONT MakeFont(const std::wstring& face, int pt, int weight)
{
	return CreateFontW(-MulDiv(pt, g.dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
		DEFAULT_PITCH | FF_DONTCARE, face.c_str());
}

void ApplyFonts()
{
	HFONT oldUi = g.fontUi;
	HFONT oldBold = g.fontBold;
	HFONT oldTitle = g.fontTitle;

	g.fontUi = MakeFont(g.face, g.pt, FW_NORMAL);
	g.fontBold = MakeFont(g.face, g.pt, FW_SEMIBOLD);
	g.fontTitle = MakeFont(g.face, g.pt + 1, FW_SEMIBOLD);
	g.listLayoutValid = false;
	g.iconLabelRowsValid = false;

	if (oldUi) DeleteObject(oldUi);
	if (oldBold) DeleteObject(oldBold);
	if (oldTitle) DeleteObject(oldTitle);
}

void DrawComposition(HDC dc, const RECT& rect, const std::wstring& base, int caret,
	const std::wstring& composition, HFONT font, int scroll)
{
	if (composition.empty()) return;
	if (caret < 0) caret = 0;
	if (caret > (int)base.size()) caret = (int)base.size();

	HGDIOBJ old = SelectObject(dc, font ? font : g.fontUi);
	std::wstring head = base.substr(0, caret);
	SIZE prefix{};
	SIZE extent{};
	GetTextExtentPoint32W(dc, head.c_str(), (int)head.size(), &prefix);
	GetTextExtentPoint32W(dc, composition.c_str(), (int)composition.size(), &extent);
	SelectObject(dc, old);

	int x = rect.left + prefix.cx - scroll;
	if (x > rect.right - S(10)) x = rect.right - S(10);
	if (x < rect.left) x = rect.left;
	RECT box{ x, rect.top, x + extent.cx + S(2), rect.bottom };
	Text(dc, composition, box, g.cAccent, font, DT_SINGLELINE | DT_VCENTER | DT_NOCLIP);
	Fill(dc, RECT{ x, box.bottom - S(4), x + extent.cx, box.bottom - S(3) }, g.cAccent);
}

// ---------------------------------------------------------------------------
//  Paths
// ---------------------------------------------------------------------------
