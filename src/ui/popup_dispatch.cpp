#include "ui/popup_state.h"
#include "ui/ui.h"
#include "platform/platform.h"

void DrawPanels(HDC dc)
{
	if (panel.type == PMenu) DrawMenu(dc);
	else if (panel.type == PAddress) DrawAddressPopup(dc);
	DrawInline(dc);
}

bool PanelMouseMove(POINT pt)
{
	if (panel.type == PNone) return false;

	bool inside = pt.x >= panel.rect.left && pt.x < panel.rect.right &&
		pt.y >= panel.rect.top && pt.y < panel.rect.bottom;

	if (panel.type == PMenu)
	{
		MenuMouseMove(pt);
		return true;
	}
	if (panel.type == PAddress)
	{
		AddressMouseMove(pt);
		return true;
	}
	return inside;
}

bool PanelLeftClick(POINT pt)
{
	if (panel.type == PNone) return false;

	bool inside = pt.x >= panel.rect.left && pt.x < panel.rect.right &&
		pt.y >= panel.rect.top && pt.y < panel.rect.bottom;
	// 二级菜单是菜单的一部分：点在它上面不能当成"点在外面"把整组关掉（第 157 条）。
	if (panel.type == PMenu && panel.subOpen &&
		pt.x >= panel.subRect.left && pt.x < panel.subRect.right &&
		pt.y >= panel.subRect.top && pt.y < panel.subRect.bottom)
		inside = true;
	if (!inside)
	{
		// 点弹层外面：这一次点击只负责关菜单，不再"穿透"到下面的列表/按钮上。
		// 真实菜单窗口有自己的捕获，就是这个效果；之前返回 false，
		// 同一次点击会继续被当成列表点击处理（看起来像穿透）。
		// 唯一例外是点在菜单栏上：那一下允许顺手切到另一个菜单。
		ClosePanels();
		return MenuIndexAt(pt) < 0;
	}

	if (panel.type == PMenu) return MenuClickInside(pt);
	if (panel.type == PAddress) return AddressClick(pt);
	return true;
}

bool PanelLeftUp(POINT pt)
{
	if (panel.type == PMenu) return MenuReleaseInside(pt);
	return panel.type != PNone;
}

bool PanelRightClick(POINT)
{
	if (panel.type == PNone) return false;
	ClosePanels();
	return true;
}

bool PanelKeyDown(WPARAM vk)
{
	if (panel.type == PNone) return false;
	if (vk == VK_ESCAPE)
	{
		// 有二级菜单时先收它，一级菜单留着——和资源管理器一致（第 157 条）。
		if (panel.type == PMenu && panel.subOpen)
		{
			CloseSubmenu();
			return true;
		}
		ClosePanels();
		return true;
	}
	if (panel.type == PMenu) return MenuKey(vk);
	if (panel.type == PAddress) return AddressKey(vk);
	return true;
}

bool PanelWheel(int delta)
{
	if (panel.type == PAddress)
	{
		AddressWheel(delta);
		return true;
	}
	return panel.type != PNone;
}
