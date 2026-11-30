#pragma once

#include "core/model.h"

#include <vector>

enum PanelType { PNone, PMenu, PSettings, PAuthor, PAddress, POpenWith };
enum EntityPanelKind { EntityNone, EntitySettings, EntityAuthor };

struct PanelItem
{
	std::wstring label;
	int command = 0;
	bool checked = false;
	bool separator = false;
	// 灰色不可点：真实菜单里"这条现在用不了"就是这个样子，别让人点了没反应。
	bool enabled = true;
};

// "打开方式"面板的一行：应用 / 添加 / 分隔线。
struct OpenWithRow
{
	std::wstring label;
	int app = -1;        // >= 0：g.openWith 的下标
	int action = 0;      // 1 = 添加应用…
	bool separator = false;
};

struct PanelState
{
	PanelType type = PNone;
	std::vector<PanelItem> items;
	RECT rect{};
	int hover = -1;
	int source = 0;
	int tabIndex = -1;
	int hoverRow = -1;
	int hoverControl = 0;
	std::vector<Entry> addressEntries;
	int addressScroll = 0;
	// "打开方式"（POpenWith）：贴着右键菜单项右侧展开的一列，带滚动。
	RECT openWithRect{};
	std::vector<OpenWithRow> openWithRows;
	int openWithHover = -1;
	int openWithScroll = 0;
	std::wstring openWithPath;
	std::wstring openWithExt;
	int openWithHotClose = -1;   // 悬停在"删除 ×"上的行
	RECT openWithAnchor{};       // 展开它的那个菜单项，重新排版时用
	int openWithEntry = -1;      // 目标条目（添加应用后要按它重建列表）
};

extern PanelState panel;

SIZE MeasureText(const std::wstring& text, HFONT font);
int TextCaretX(HDC dc, const std::wstring& text, int caret, HFONT font);
void PlacePanel(int width, int height, const RECT& anchor);
void OpenEntityPanel(EntityPanelKind kind, int baseWidth, int baseHeight);
bool EntityPanelOpen();
void RaiseEntityPanel();
bool AnyPanelOpen();
void CloseEntityPanel();
void RepositionEntityPanel();
void InvalidateEntityPanel();
void OpenMenu(const std::vector<PanelItem>& items, const RECT& anchor, int source, int tabIndex);
void OpenPanel(PanelType type);
void DrawPanelFrame(HDC dc, RECT rect);
void DrawPanelClose(HDC dc, const RECT& content, bool hot);
RECT PanelCloseRect(const RECT& content);
void DrawTick(HDC dc, RECT box, COLORREF color);
void DrawChevronSmall(HDC dc, RECT box, int direction, COLORREF color);

void DrawMenu(HDC dc);
void DrawAddressPopup(HDC dc);
void DrawSettings(HDC dc);
void DrawAuthor(HDC dc);
void DrawInline(HDC dc);
void DrawOpenWith(HDC dc);

// "打开方式"列表：贴着某个菜单项右侧展开。
void OpenOpenWithPanel(const RECT& anchor, int entryIndex);
void OpenWithMouseMove(POINT pt);
bool OpenWithClick(POINT pt);
bool OpenWithKey(WPARAM vk);
void OpenWithWheel(int delta);

void MenuMouseMove(POINT pt);
bool MenuClickInside(POINT pt);
bool MenuKey(WPARAM vk);

void AddressMouseMove(POINT pt);
bool AddressClick(POINT pt);
bool AddressKey(WPARAM vk);
void AddressWheel(int delta);

void SettingsMouseMove(POINT pt);
bool SettingsClick(POINT pt);
