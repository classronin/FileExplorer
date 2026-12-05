#include "ui/sidebar_input.h"
#include "core/model.h"
#include "platform/platform.h"
#include "ui/sidebar_ops.h"
#include "ui/ui.h"
#include "ui/ui_event.h"

namespace
{
bool InRect(const RECT& rect, POINT pt)
{
	return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

RECT PointRect(POINT pt)
{
	return RECT{ pt.x, pt.y, pt.x, pt.y };
}

bool InSidebar(POINT pt)
{
	return InRect(SidebarRect(), pt);
}

// 侧栏自己的模态状态：拖动滚动条、按住标签待拖、正在拖标签。
// 这三种状态下光标可能已经跑出面板，甚至跑出窗口，仍然归侧栏收尾。
bool SidebarModalActive()
{
	return g.sidebarScrollDrag || g.pressTab >= 0 || g.dragTabActive;
}

// ---------------------------------------------------------------------------
//  处理器：按下
// ---------------------------------------------------------------------------

bool PollLeftDown(const UiEvent& ev)
{
	if (!InSidebar(ev.pt)) return false;
	// 分隔条不是面板内容，它属于窗口边框（window_input.cpp 先处理）。
	if (InRect(SidebarSplitterRect(), ev.pt)) return false;
	return true;
}

bool HandleLeftDown(const UiEvent& ev)
{
	const SidebarHit hit = SidebarHitAt(ev.pt);
	switch (hit.kind)
	{
	case SidebarHitScroll:
		SidebarOps::BeginScrollDrag(ev.pt, ev.hwnd);
		return true;
	case SidebarHitGroup:
		SidebarOps::ToggleGroup(hit.index);
		return true;
	case SidebarHitFolder:
		SidebarOps::OpenFolder(hit.index, hit.folder, ev.ctrl);
		return true;
	case SidebarHitExpand:
		// 箭头只负责展开/收起：标签行的箭头是根目录，目录行的箭头是那个目录。
		if (hit.folder.empty()) SidebarOps::ToggleExpand(hit.index);
		else SidebarOps::ToggleDir(hit.folder);
		return true;
	case SidebarHitNode:
		// 点目录行 = 这个标签进到那个目录；Ctrl 在新标签里打开（第 171 条）。
		SidebarOps::OpenFolder(hit.index, hit.folder, ev.ctrl);
		return true;
	case SidebarHitTabClose:
		SidebarOps::CloseTabAt(hit.index);
		return true;
	case SidebarHitTab:
		if (SidebarOps::ActivateTab(hit.index))
			SidebarOps::BeginTabPress(hit.index, ev.pt, ev.hwnd);
		return true;
	default:
		// 面板空白：不消费。窗口层还要在这里做"点空白就提交行内编辑"。
		return false;
	}
}

// ---------------------------------------------------------------------------
//  处理器：移动
// ---------------------------------------------------------------------------

bool PollMouseMove(const UiEvent& ev)
{
	return SidebarModalActive() || InSidebar(ev.pt);
}

bool HandleMouseMove(const UiEvent& ev)
{
	if (g.sidebarScrollDrag)
	{
		if (!ev.leftDown)
		{
			// 在窗口外抬手、捕获丢了：立刻收尾，别让滑块继续跟着光标跑。
			SidebarOps::EndScrollDrag(ev.hwnd, ev.pt);
			return true;
		}
		SidebarOps::DragScroll(ev.pt);
		return true;
	}

	if (g.dragTabActive)
	{
		SidebarOps::DragTab(ev.hwnd, ev.pt);
		return true;
	}

	if (g.pressTab >= 0)
	{
		if (!ev.leftDown)
		{
			SidebarOps::CancelTabPress();
			if (ev.hwnd && GetCapture() == ev.hwnd) ReleaseCapture();
			return true;
		}
		SidebarOps::TabPressMove(ev.hwnd, ev.pt);
		if (g.dragTabActive)
		{
			SidebarOps::DragTab(ev.hwnd, ev.pt);
			return true;
		}
		// 还没过拖动阈值：不消费，窗口层照常更新 hover（悬停提示、行高亮都靠它）。
		return false;
	}

	// 只是光标路过面板：同样交给窗口层的 UpdateHover 统一算，这里不重复。
	return false;
}

// ---------------------------------------------------------------------------
//  处理器：抬起
// ---------------------------------------------------------------------------

bool PollLeftUp(const UiEvent& ev)
{
	(void)ev;
	return SidebarModalActive();
}

bool HandleLeftUp(const UiEvent& ev)
{
	bool handled = false;
	if (SidebarOps::EndTabPress(ev.hwnd, ev.pt)) handled = true;
	if (SidebarOps::EndScrollDrag(ev.hwnd, ev.pt)) handled = true;
	return handled;
}

// ---------------------------------------------------------------------------
//  处理器：滚轮 / 右键
// ---------------------------------------------------------------------------

bool PollWheel(const UiEvent& ev)
{
	return !PanelOpen() && InSidebar(ev.pt);
}

bool HandleWheel(const UiEvent& ev)
{
	SidebarOps::Wheel(ev.wheelDelta, ev.pt);
	return true;
}

bool PollRightUp(const UiEvent& ev)
{
	return InSidebar(ev.pt);
}

bool HandleRightUp(const UiEvent& ev)
{
	const SidebarHit hit = SidebarHitAt(ev.pt);
	switch (hit.kind)
	{
	case SidebarHitGroup:
		SidebarOps::MenuGroup(hit.index, hit.row);
		return true;
	case SidebarHitTab:
	case SidebarHitTabClose:
		SidebarOps::MenuTab(hit.index, hit.row);
		return true;
	case SidebarHitExpand:
		// 标签行的箭头仍然给标签菜单；目录行的箭头跟目录行一样算空白（原行为）。
		if (hit.folder.empty()) SidebarOps::MenuTab(hit.index, hit.row);
		else SidebarOps::MenuBlank(hit.row);
		return true;
	default:
		// 滚动条、子文件夹行、空白：都是"面板空白"的菜单（和第一版行为一致）。
		SidebarOps::MenuBlank(hit.kind == SidebarHitNone ? PointRect(ev.pt) : hit.row);
		return true;
	}
}

// ---------------------------------------------------------------------------
//  命中
// ---------------------------------------------------------------------------

bool RowHitForTab(int tab, RECT& row)
{
	const int index = SidebarRowOfTab(tab);
	if (index < 0) return false;
	row = SidebarItemRect(index);
	return true;
}

bool RowHitForGroup(int group, RECT& row)
{
	const int index = SidebarRowOfGroup(group);
	if (index < 0) return false;
	row = SidebarItemRect(index);
	return true;
}
}

SidebarHit SidebarHitAt(POINT pt)
{
	SidebarHit hit;
	hit.row = PointRect(pt);
	if (!InSidebar(pt)) return hit;

	// 顺序就是优先级（第 171 条把箭头提到目录行前面：目录行的箭头只有 14px，
	// 让"点名字切视图"去抢它，箭头就成了死按钮）：
	// 滚动条 > 分组头 > 展开箭头 > 目录行 > 标签（含关闭叉）> 空白。
	if (OverSidebarScrollbar(pt))
	{
		hit.kind = SidebarHitScroll;
		return hit;
	}

	const int group = SidebarGroupAt(pt);
	if (group >= 0)
	{
		hit.kind = SidebarHitGroup;
		hit.index = group;
		RowHitForGroup(group, hit.row);
		return hit;
	}

	const int expandRow = SidebarExpandRowAt(pt);
	if (expandRow >= 0)
	{
		const SidebarRowRef& item = SidebarRows()[expandRow];
		hit.kind = SidebarHitExpand;
		hit.index = item.tab;
		hit.folder = item.path;
		hit.row = SidebarItemRect(expandRow);
		return hit;
	}

	std::wstring folder;
	const int owner = SidebarFolderAt(pt, folder);
	if (owner >= 0 && !folder.empty())
	{
		hit.kind = SidebarHitNode;
		hit.index = owner;
		hit.folder = folder;
		hit.row = SidebarItemRect(SidebarRowAt(pt));
		return hit;
	}

	const int tab = SidebarTabAt(pt);
	if (tab >= 0)
	{
		hit.kind = SidebarCloseAt(pt) == tab ? SidebarHitTabClose : SidebarHitTab;
		hit.index = tab;
		RowHitForTab(tab, hit.row);
		return hit;
	}

	hit.kind = SidebarHitBlank;
	return hit;
}

void SidebarRegisterHandlers()
{
	static const UiHandler handlers[] =
	{
		{ "sidebar.leftdown", UiEvLeftDown, UiRegionSidebar, 50, true, PollLeftDown, HandleLeftDown },
		{ "sidebar.leftup", UiEvLeftUp, UiRegionSidebar, 50, true, PollLeftUp, HandleLeftUp },
		{ "sidebar.mousemove", UiEvMouseMove, UiRegionSidebar, 50, true, PollMouseMove, HandleMouseMove },
		{ "sidebar.wheel", UiEvWheel, UiRegionSidebar, 50, true, PollWheel, HandleWheel },
		{ "sidebar.rightup", UiEvRightUp, UiRegionSidebar, 50, true, PollRightUp, HandleRightUp },
	};
	for (const UiHandler& handler : handlers) UiRegisterHandler(handler);
}
