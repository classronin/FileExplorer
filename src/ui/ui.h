#pragma once
#include "core/model.h"

int TitleButtonAt(POINT pt);
RECT MenuItemRect(int index);
int MenuIndexAt(POINT pt);
int ToolbarButtonAt(POINT pt);
RECT AddressRect();
// 地址栏编辑态的水平滚动量（像素）：插入符不动就不动字。
int AddressTextScroll(HDC dc, const RECT& text);
void DrawAddressBar(HDC dc);
int AddressPartAt(POINT pt);
int AddressChevronAt(POINT pt);
RECT AddressChevronRect(int index);
int AddressPartCount();
std::wstring AddressPartTarget(int index);
void OpenAddressMenu(const RECT& anchor);
void OpenAddressContents(const std::wstring& path, const RECT& anchor);
RECT SearchRect();
// 工具栏右侧两个按钮（第 184 条）：`终端` 与它的 `v` 下拉，位置在地址栏和搜索框之间。
RECT TerminalButtonRect();
RECT TerminalDropRect();
// 标签面板的一行。三样东西别混：
//   组头行：!isTab 且 group >= 0
//   标签行：isTab，depth = 0，path 为空（它自己就是 g.tabs[tab]）
//   目录行：depth >= 1，path 是完整目录路径，tab 是它属于哪个标签
// 凡是"屏幕位置"走行号，凡是"这个标签"走 tab，凡是"这个目录"走 path（第 171 条）。
struct SidebarRowRef
{
	int group = -1;
	int tab = -1;
	std::wstring path;
	int depth = 0;
	bool isTab = false;
};
// 行表由 g.tabs / g.tabGroups / g.dirNodes 派生，本身没有状态，缓存一份（第 170/171 条）：
// 键包含标签数、分组数、每个标签的 group 与根部、每个分组是否折叠、每个目录节点的
// 展开态与 revision。任何一个变了键就变，绝不返回过期行表。
const std::vector<SidebarRowRef>& SidebarRows();
int SidebarRowOfTab(int tabIndex);
int SidebarRowOfGroup(int groupIndex);
// 光标压在第几行（行号），没有就是 -1。
int SidebarRowAt(POINT pt);
int SidebarTabAt(POINT pt);
int SidebarGroupAt(POINT pt);
// 目录行：返回它所属的标签，并把完整路径写进 folder；不是目录行返回 -1。
int SidebarFolderAt(POINT pt, std::wstring& folder);
int SidebarCloseAt(POINT pt);
// 压在展开箭头上：返回行号（标签行/目录行都算），否则 -1。
int SidebarExpandRowAt(POINT pt);
int SidebarSlotAt(POINT pt);
RECT SidebarItemRect(int rowIndex);
void ClampSidebarScroll();
void ScrollSidebar(int delta);
void EnsureSidebarVisible(int index);
// 标签面板自己的滚动条：轨道高度 = 标签面板高度（不是视图高度，第 116 条）。
bool SidebarScrollVisible();
int SidebarScrollWidth();
bool OverSidebarScrollbar(POINT pt);
void BeginSidebarScrollDrag(POINT pt);
void DragSidebarScroll(POINT pt);
void EndSidebarScrollDrag();

void DrawChrome(HDC dc);
void DrawLock(HDC dc, RECT box, COLORREF color);
bool UpdateHover(POINT pt);
void ClearHover();
#pragma once
#include "core/model.h"

int HeaderH();
int RowH();
// "驱动器"虚拟目录（kDrivesPath）：自己的行布局，不受查看视图影响。
bool DrivesView();
bool IconViewMode();
int IconLabelLines();
int IconLabelLineHeight(HDC dc = nullptr);
int IconPx();
int CellW();
int CellH();
struct IconLabelLine
{
	int start = 0;
	int end = 0;
	bool ellipsis = false;
};
std::vector<IconLabelLine> IconLabelLayout(HDC dc, const std::wstring& text, int maxWidth,
	int maxLines, bool ellipsis);
int IconColumns();
// 驱动器页的平铺网格（固定宽 tile、多列流动），tile 宽度随最长名称自适应。
int DriveColumns();
int DriveTileH();
int DriveTileWCalc();
void ResetDriveTileWidth();
int ContentH();
int ViewportH();
int ListScrollW();
int ListScrollH();
int ListRows();
int ListContentW();
int ListViewportW();

RECT ItemRect(int visibleIndex);
RECT NameRect(int visibleIndex);
int ItemAt(POINT pt);
int DetailsDividerAt(POINT pt);
int DetailsColumnAt(POINT pt);
// 单击表头：按该列排序，重复点按切换升降序。
void ApplyDetailsSort(int column);
// 表头按下即排序（拖动换列时会回滚）。
void BeginHeaderSort(int column, POINT pt);
void BeginDetailsResize(int column, POINT pt);
void DragDetailsResize(POINT pt);
void EndDetailsResize();
void BeginDetailsColumnDrag(int column, POINT pt);
void DragDetailsColumn(POINT pt);
void EndDetailsColumnDrag();
int VisibleAt(int entryIndex);
bool HitListItemContent(int visibleIndex, POINT pt);
bool HitListItemContent(int visibleIndex, const RECT& rect);

void DrawList(HDC dc);
void ClampScroll();
void EnsureVisible(int visibleIndex);
int TotalVisible();
void ScrollList(int delta);
void ScrollListX(int delta);

bool OverScrollbar(POINT pt);
void BeginScrollbarDrag(POINT pt);
void DragScrollbar(POINT pt);
void EndScrollbarDrag();
bool OverHScrollbar(POINT pt);
void BeginHScrollbarDrag(POINT pt);
void DragHScrollbar(POINT pt);
void EndHScrollbarDrag();

void RequestVisibleThumbs();
#pragma once
#include "core/model.h"

bool PanelOpen();
bool EntityPanelOpen();
void CloseEntityPanel();
void RepositionEntityPanel();
void InvalidateEntityPanel();
bool MenuOpen();
bool MenuOpenFor(int source);
void ClosePanels();
void DrawPanels(HDC dc);
bool PanelMouseMove(POINT pt);
bool PanelLeftClick(POINT pt);
// 弹层里的抬手：菜单靠它才执行命令（按下只记位置）。
bool PanelLeftUp(POINT pt);
bool PanelRightClick(POINT pt);
bool PanelKeyDown(WPARAM vk);
bool PanelWheel(int delta);

void OpenViewMenu(const RECT& anchor);
// 工具栏"终端 v"的下拉（第 184/186 条）。
void OpenTerminalMenu(const RECT& anchor);
// groupIndex >= 0 时是按在分组头上的菜单（第 166 条）。
void OpenSidebarMenu(const RECT& anchor, int tabIndex, int groupIndex = -1);
void OpenListMenu(const RECT& anchor);
void OpenDetailsHeaderMenu(const RECT& anchor);
void OpenBackgroundMenu(const RECT& anchor);
void OpenSettingsPanel(const RECT& anchor);
void OpenAuthorPanel(const RECT& anchor);

void FocusEdit(int target, bool selectAll = false);
void BlurEdit();
bool EditKeyDown(WPARAM vk, bool ctrl, bool shift);
bool EditChar(wchar_t ch);
void EditPaste();
void EditCopy(bool cut);
void EditSelectAll();
void EditMouseDown(POINT pt);
void EditMouseMove(POINT pt);
void EditMouseUp();
bool EditHasSelection();
void EditSelectionRange(int& start, int& end);
RECT EditTextRect();
void UpdateImePosition();
RECT EditRect();

void BeginRename(int entryIndex);
// 标签备注的内联编辑：编辑框落在标签行里，回车提交，Esc 取消（第 154 条）。
void BeginTabRemark(int index);
void BeginTabGroupRename(int groupIndex);
void BeginNewFolder();
void CommitInline(bool accept);
// 标签面板里画这一轮的备注输入框（列表那边不画）。
void DrawTabRemark(HDC dc);

// 删除确认（自绘）：模态，Esc/点面板外 = 取消，Enter = 默认"是"。
void OpenDeleteConfirm(const std::vector<std::wstring>& paths);
bool ConfirmOpen();
void DrawConfirm(HDC dc);
bool ConfirmMouseMove(POINT pt);
bool ConfirmLeftClick(POINT pt);
bool ConfirmKeyDown(WPARAM vk);



void HoverTipMouseMove(POINT pt);
void HoverTipTick();
// 系统 hover 到点（WM_MOUSEHOVER）。
void HoverTipHover(POINT pt);
// 启动时先把提示窗口建好。
void InitHoverTip();
void CloseHoverTip();
// 关闭时释放提示框窗口与 GDI 刷子。
void DestroyHoverTipWindow();
// 文件夹体积到达：partial=true 是遍历途中的下界（每 400ms 一次），false 是最终值。
void HoverTipFolderSizeReady(const std::wstring& path, uint64_t size, bool partial);
// 链接（junction / symlink）的左下角箭头：缩略图、地址栏这类"已经画完一张图"的地方补调用。
void DrawEntryIconOverlay(HDC dc, const Entry& entry, int px, RECT box);
// 分辨率/时长到达：提示框正显示这一项就原地更新。
void HoverTipDimensionReady(const std::wstring& path);
