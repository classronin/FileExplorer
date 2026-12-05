#pragma once

#include "core/model.h"

#include <vector>

enum PanelType { PNone, PMenu, PSettings, PAuthor, PAddress };
enum EntityPanelKind { EntityNone, EntitySettings, EntityAuthor };

struct PanelItem
{
	std::wstring label;
	int command = 0;
	bool checked = false;
	bool separator = false;
	// 灰色不可点：真实菜单里"这条现在用不了"就是这个样子，别让人点了没反应。
	bool enabled = true;
	// 子菜单项的载荷：目前只有"打开方式 >"用它带 g.openWith 的下标（第 159 条）。
	int param = -1;
	// 有子项就是这个项的二级菜单（第 157 条）：光标压上去向右展开，
	// 点它本身不执行命令——和资源管理器里 "7-Zip >" 一样。
	std::vector<PanelItem> children;
};

struct PanelState
{
	PanelType type = PNone;
	std::vector<PanelItem> items;
	RECT rect{};
	int hover = -1;
	int source = 0;
	int tabIndex = -1;
	// 按在分组头上时的分组下标（第 166 条）；不是分组菜单时为 -1。
	int groupIndex = -1;
	int hoverRow = -1;
	int hoverControl = 0;
	std::vector<Entry> addressEntries;
	int addressScroll = 0;
	// "打开方式 >"子菜单执行时要知道打哪个文件、哪个扩展名：
	// 开菜单时存一份，命令跑起来时菜单已经关了也不影响（第 159 条）。
	std::wstring openWithPath;
	std::wstring openWithExt;
	// 菜单的"按下—抬起"状态：系统菜单是按下只记位置、抬手才算选中
	// （about-menus.md：ENTER "chooses the item as if the user released the mouse button"）。
	// 0 = 没按，1 = 按在一级项，2 = 按在子菜单项（第 160 条）。
	int pressLevel = 0;
	int pressIndex = -1;
	// 二级菜单（菜单 → 子菜单，只做一层）：贴着父项右侧展开。
	bool subOpen = false;
	int subParent = -1;
	std::vector<PanelItem> subItems;
	RECT subRect{};
	int subHover = -1;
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


// 二级菜单：展开/收起（Esc、点别处、切一级菜单时都要收它）。
void CloseSubmenu();

void MenuMouseMove(POINT pt);
bool MenuClickInside(POINT pt);
// 抬手：按下与抬起落在同一项才算选中，拖出去松手＝取消（和系统菜单一致）。
bool MenuReleaseInside(POINT pt);
bool MenuKey(WPARAM vk);

void AddressMouseMove(POINT pt);
bool AddressClick(POINT pt);
bool AddressKey(WPARAM vk);
void AddressWheel(int delta);

void SettingsMouseMove(POINT pt);
bool SettingsClick(POINT pt);
