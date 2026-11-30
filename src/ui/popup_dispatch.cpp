#include "ui/popup_state.h"
#include "ui/ui.h"
#include "platform/platform.h"

void DrawPanels(HDC dc)
{
	if (panel.type == PMenu) DrawMenu(dc);
	else if (panel.type == PAddress) DrawAddressPopup(dc);
	else if (panel.type == POpenWith) DrawOpenWith(dc);
	DrawInline(dc);
}

bool PanelMouseMove(POINT pt)
{
	if (panel.type == PNone) return false;

	if (panel.type == POpenWith)
	{
		OpenWithMouseMove(pt);
		return true;
	}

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

	if (panel.type == POpenWith)
		return OpenWithClick(pt);

	bool inside = pt.x >= panel.rect.left && pt.x < panel.rect.right &&
		pt.y >= panel.rect.top && pt.y < panel.rect.bottom;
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
		ClosePanels();
		return true;
	}
	if (panel.type == POpenWith) return OpenWithKey(vk);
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
	if (panel.type == POpenWith)
	{
		OpenWithWheel(delta);
		return true;
	}
	return panel.type != PNone;
}
