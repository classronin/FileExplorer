#include "ui/popup_state.h"
#include "ui/pane.h"
#include "ui/ui.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "app/app.h"

#include <algorithm>
#include <cstdio>
#include <imm.h>

void OpenAuthorPanel(const RECT&)
{
	OpenEntityPanel(EntityAuthor, 220, 284);
}

// ---------------------------------------------------------------------------
//  Settings geometry
// ---------------------------------------------------------------------------
void DrawAuthor(HDC dc)
{
	DrawPanelFrame(dc, panel.rect);

	int content = S(200);
	int left = panel.rect.left + (panel.rect.right - panel.rect.left - content) / 2;

	RECT title{ left, panel.rect.top + S(12), left + content, panel.rect.top + S(38) };
	Text(dc, L"ClassRonin", title, kBrandOrange, g.fontTitle, DT_SINGLELINE | DT_VCENTER | DT_CENTER);

	RECT subtitle{ left, panel.rect.top + S(40), left + content, panel.rect.top + S(64) };
	Text(dc, L"请我喝杯咖啡", subtitle, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_CENTER);

	RECT box{ left, panel.rect.top + S(72), left + content, panel.rect.top + S(72) + content };
	if (g.qr)
	{
		HDC memory = CreateCompatibleDC(dc);
		HGDIOBJ old = SelectObject(memory, g.qr);
		SetStretchBltMode(dc, HALFTONE);
		StretchBlt(dc, box.left, box.top, box.right - box.left, box.bottom - box.top,
			memory, 0, 0, 200, 200, SRCCOPY);
		SelectObject(memory, old);
		DeleteDC(memory);
	}
	Frame(dc, box, g.cBorder);
	DrawPanelClose(dc, panel.rect, panel.hoverControl == 100);
}
