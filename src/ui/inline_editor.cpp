#include "ui/popup_state.h"
#include "ui/pane.h"
#include "ui/ui.h"
#include "ui/inline_internal.h"
#include "platform/platform.h"
#include "filesystem/filesystem.h"
#include "navigation/navigation.h"
#include "app/app.h"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <imm.h>
#include <string>
#include <unordered_set>

static int InlineScroll(HDC dc, const RECT& text)
{
	if (g.focus != FocusInline) return 0;
	int view = text.right - text.left;
	if (view <= 0) return 0;
	int width = TextCaretX(dc, g.inlineText, (int)g.inlineText.size(), g.fontUi);
	if (width <= view) return 0;

	int caretX = TextCaretX(dc, g.inlineText, g.inlineCaret, g.fontUi);
	int margin = S(4);
	int scroll = 0;
	if (caretX < margin) scroll = caretX - margin;
	else if (caretX > view - margin) scroll = caretX - (view - margin);
	if (scroll < 0) scroll = 0;
	int maxScroll = width - view + S(2);
	if (scroll > maxScroll) scroll = maxScroll;
	return scroll;
}


static bool InlineMultiline()
{
	// 标签备注永远是单行：它在标签面板里，没有"图标视图"这回事（第 154 条）。
	if (g.inlineTabRemark) return false;
	// 图标视图的标签本来就是多行换行显示，编辑时必须跟标签一致地换行；
	// 列表/详情视图的标签是单行，编辑框也保持单行。
	return IconViewMode();
}

static std::vector<IconLabelLine> InlineLayout(HDC dc, const RECT& text)
{
	// 编辑时不截断；所有字符都要能定位光标。显示时由 DrawInline 只画可见行。
	return IconLabelLayout(dc, g.inlineText, text.right - text.left, 0, false);
}

static bool InlineCaretPoint(HDC dc, const RECT& text, int index, POINT& point, int& lineIndex)
{
	std::vector<IconLabelLine> lines = InlineLayout(dc, text);
	if (lines.empty())
	{
		point = POINT{ text.left, text.top };
		lineIndex = 0;
		return true;
	}
	int lineHeight = IconLabelLineHeight(dc);
	if (index < 0) index = 0;
	if (index > (int)g.inlineText.size()) index = (int)g.inlineText.size();
	lineIndex = (int)lines.size() - 1;
	for (int i = 0; i < (int)lines.size(); ++i)
	{
		if (index < lines[i].end || (i == (int)lines.size() - 1 && index <= lines[i].end))
		{
			lineIndex = i;
			break;
		}
		if (index == lines[i].end && i + 1 < (int)lines.size()) continue;
	}
	IconLabelLine& line = lines[lineIndex];
	int offset = index - line.start;
	if (offset < 0) offset = 0;
	if (offset > line.end - line.start) offset = line.end - line.start;
	std::wstring prefix = g.inlineText.substr(line.start, offset);
	int x = text.left + TextCaretX(dc, prefix, (int)prefix.size(), g.fontUi);
	int y = text.top + lineIndex * lineHeight;
	point = POINT{ x, y };
	return true;
}

static int InlineLineIndexAt(HDC dc, const RECT& text, int index)
{
	std::vector<IconLabelLine> lines = IconLabelLayout(dc, g.inlineText, text.right - text.left, 0, false);
	if (lines.empty()) return 0;
	if (index < 0) index = 0;
	if (index > (int)g.inlineText.size()) index = (int)g.inlineText.size();
	for (int i = 0; i < (int)lines.size(); ++i)
	{
		if (index < lines[i].end || (i == (int)lines.size() - 1 && index <= lines[i].end)) return i;
	}
	return (int)lines.size() - 1;
}

static void DrawInlineMultiline(HDC dc)
{
	Fill(dc, g.inlineRect, g.cSurface);
	Frame(dc, g.inlineRect, g.cAccent);
	RECT text{ g.inlineRect.left + S(6), g.inlineRect.top, g.inlineRect.right - S(6), g.inlineRect.bottom };
	int saved = SaveDC(dc);
	IntersectClipRect(dc, text.left, text.top, text.right, text.bottom);

	int lineHeight = IconLabelLineHeight(dc);
	std::vector<IconLabelLine> lines = InlineLayout(dc, text);
	int start = 0;
	int end = 0;
	bool hasSelection = g.focus == FocusInline && EditHasSelection();
	if (hasSelection) EditSelectionRange(start, end);

	for (int i = 0; i < (int)lines.size(); ++i)
	{
		int lineTop = text.top + i * lineHeight;
		if (lineTop >= text.bottom) break;
		int lineBottom = (std::min)(lineTop + lineHeight, (int)text.bottom);
		const IconLabelLine& line = lines[i];
		int selStart = (std::max)(start, line.start);
		int selEnd = (std::min)(end, line.end);
		if (hasSelection && selStart < selEnd)
		{
			std::wstring leftText = g.inlineText.substr(line.start, selStart - line.start);
			std::wstring selectedText = g.inlineText.substr(line.start, selEnd - line.start);
			int x1 = text.left + TextCaretX(dc, leftText, (int)leftText.size(), g.fontUi);
			int x2 = text.left + TextCaretX(dc, selectedText, (int)selectedText.size(), g.fontUi);
			Fill(dc, RECT{ x1, lineTop + S(2), x2, lineBottom - S(2) }, g.cEditSelect);
		}
	}

	for (int i = 0; i < (int)lines.size(); ++i)
	{
		int lineTop = text.top + i * lineHeight;
		if (lineTop >= text.bottom) break;
		const IconLabelLine& line = lines[i];
		std::wstring part = g.inlineText.substr(line.start, line.end - line.start);
		RECT lineRect{ text.left, lineTop, text.right, (std::min)(lineTop + lineHeight, (int)text.bottom) };
		Text(dc, part, lineRect, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
	}

	if (hasSelection)
	{
		for (int i = 0; i < (int)lines.size(); ++i)
		{
			int lineTop = text.top + i * lineHeight;
			if (lineTop >= text.bottom) break;
			const IconLabelLine& line = lines[i];
			int selStart = (std::max)(start, line.start);
			int selEnd = (std::min)(end, line.end);
			if (selStart >= selEnd) continue;
			std::wstring leftText = g.inlineText.substr(line.start, selStart - line.start);
			std::wstring selectedText = g.inlineText.substr(line.start, selEnd - line.start);
			int x1 = text.left + TextCaretX(dc, leftText, (int)leftText.size(), g.fontUi);
			int x2 = text.left + TextCaretX(dc, selectedText, (int)selectedText.size(), g.fontUi);
			std::wstring part = g.inlineText.substr(line.start, line.end - line.start);
			RECT lineRect{ text.left, lineTop, text.right, (std::min)(lineTop + lineHeight, (int)text.bottom) };
			int clip = SaveDC(dc);
			IntersectClipRect(dc, x1, lineTop, x2, lineRect.bottom);
			Text(dc, part, lineRect, g.cEditSelectText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
			RestoreDC(dc, clip);
		}
	}

	POINT caret{ text.left, text.top };
	int lineIndex = 0;
	if (g.focus == FocusInline && InlineCaretPoint(dc, text, g.inlineCaret, caret, lineIndex))
	{
		if (g.caretOn)
		{
			int top = text.top + lineIndex * lineHeight;
			int bottom = (std::min)(top + lineHeight, (int)text.bottom);
			int x = (std::max)((int)text.left, (std::min)((int)caret.x, (int)text.right - S(2)));
			Line(dc, x, top + S(2), x, bottom - S(2), g.cText);
		}
		if (!g.composition.empty())
		{
			int top = text.top + lineIndex * lineHeight;
			int bottom = (std::min)(top + lineHeight, (int)text.bottom);
			HDC measure = dc;
			HGDIOBJ oldFont = SelectObject(measure, g.fontUi);
			SIZE extent{};
			GetTextExtentPoint32W(measure, g.composition.c_str(), (int)g.composition.size(), &extent);
			SelectObject(measure, oldFont);
			RECT box{ (int)caret.x, top, (std::min)((int)text.right, (int)(caret.x + extent.cx + S(2))), bottom };
			Text(dc, g.composition, box, g.cAccent, g.fontUi, DT_SINGLELINE | DT_VCENTER | DT_NOCLIP);
			Fill(dc, RECT{ (int)caret.x, bottom - S(4), (std::min)((int)text.right, (int)(caret.x + extent.cx)), bottom - S(3) }, g.cAccent);
		}
	}

	RestoreDC(dc, saved);
}

// 单行编辑框：重命名（非图标视图）与标签备注共用这一份画法。
static void DrawInlineSingle(HDC dc)
{
	Fill(dc, g.inlineRect, g.cSurface);
	Frame(dc, g.inlineRect, g.cAccent);
	RECT text{ g.inlineRect.left + S(6), g.inlineRect.top, g.inlineRect.right - S(6), g.inlineRect.bottom };
	int scroll = InlineScroll(dc, text);
	int saved = SaveDC(dc);
	IntersectClipRect(dc, text.left, text.top, text.right, text.bottom);
	int selLeft = 0;
	int selRight = 0;
	bool hasSelection = g.focus == FocusInline && EditHasSelection();
	if (hasSelection)
	{
		int start = 0;
		int end = 0;
		EditSelectionRange(start, end);
		selLeft = text.left + TextCaretX(dc, g.inlineText, start, g.fontUi) - scroll;
		selRight = text.left + TextCaretX(dc, g.inlineText, end, g.fontUi) - scroll;
		selLeft = (std::max)(selLeft, (int)text.left);
		selRight = (std::min)(selRight, (int)text.right);
		hasSelection = selRight > selLeft;
		if (hasSelection)
			Fill(dc, RECT{ selLeft, text.top + S(3), selRight, text.bottom - S(3) }, g.cEditSelect);
	}
	RECT shifted = text;
	shifted.left -= scroll;
	shifted.right = shifted.left + TextCaretX(dc, g.inlineText, (int)g.inlineText.size(), g.fontUi) + S(2);
	Text(dc, g.inlineText, shifted, g.cText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
	if (hasSelection)
	{
		int selected = SaveDC(dc);
		IntersectClipRect(dc, selLeft, text.top, selRight, text.bottom);
		Text(dc, g.inlineText, shifted, g.cEditSelectText, g.fontUi, DT_SINGLELINE | DT_VCENTER);
		RestoreDC(dc, selected);
	}
	if (g.focus == FocusInline && g.caretOn)
	{
		int x = text.left + TextCaretX(dc, g.inlineText, g.inlineCaret, g.fontUi) - scroll;
		if (x < text.left) x = text.left;
		if (x > text.right - S(2)) x = text.right - S(2);
		Line(dc, x, text.top + S(3), x, text.bottom - S(3), g.cText);
	}
	if (g.focus == FocusInline)
		DrawComposition(dc, shifted, g.inlineText, g.inlineCaret, g.composition, g.fontUi);
	RestoreDC(dc, saved);
}

void DrawInline(HDC dc)
{
	if (!g.inlineOpen) return;
	// 标签备注、分组名的输入框画在标签面板里（DrawSidebar → DrawTabRemark），
	// 不进列表绘制：列表 Pane 是另一个子窗口，画在这边会被裁掉（第 167 条修）。
	if (g.inlineTabRemark || g.inlineTabGroup) return;
	if (InlineMultiline())
	{
		DrawInlineMultiline(dc);
		return;
	}
	DrawInlineSingle(dc);
}

void DrawTabRemark(HDC dc)
{
	// 一个函数画两种行内编辑：标签备注（第 154 条）与分组名（第 166 条）。
	// 两者都在侧栏里，位置由 g.inlineRect 决定，绘制代码完全一样。
	if (!g.inlineOpen || !(g.inlineTabRemark || g.inlineTabGroup)) return;
	DrawInlineSingle(dc);
}
static std::wstring* EditBuffer()
{
	if (g.focus == FocusAddress) return &g.address;
	if (g.focus == FocusSearch) return &g.filter;
	if (g.focus == FocusInline) return &g.inlineText;
	return nullptr;
}

static int* EditCaretPtr()
{
	if (g.focus == FocusAddress) return &g.addressCaret;
	if (g.focus == FocusSearch) return &g.filterCaret;
	if (g.focus == FocusInline) return &g.inlineCaret;
	return nullptr;
}

static int* EditAnchorPtr()
{
	if (g.focus == FocusAddress) return &g.addressAnchor;
	if (g.focus == FocusSearch) return &g.filterAnchor;
	if (g.focus == FocusInline) return &g.inlineAnchor;
	return nullptr;
}

RECT EditRect()
{
	if (g.focus == FocusAddress) return AddressRect();
	if (g.focus == FocusSearch) return SearchRect();
	return g.inlineRect;
}

RECT EditTextRect()
{
	RECT box = EditRect();
	if (g.focus == FocusAddress) return RECT{ box.left + S(9), box.top, box.right - S(8), box.bottom };
	if (g.focus == FocusSearch) return RECT{ box.left + S(28), box.top, box.right - S(8), box.bottom };
	if (g.focus == FocusInline) return RECT{ box.left + S(6), box.top, box.right - S(6), box.bottom };
	return box;
}

bool EditHasSelection()
{
	int* caret = EditCaretPtr();
	int* anchor = EditAnchorPtr();
	return caret && anchor && *caret != *anchor;
}

void EditSelectionRange(int& start, int& end)
{
	int* caret = EditCaretPtr();
	int* anchor = EditAnchorPtr();
	start = 0;
	end = 0;
	if (!caret || !anchor) return;
	start = std::min(*caret, *anchor);
	end = std::max(*caret, *anchor);
}

static int EditNormalize(int value, int length)
{
	if (value < 0) return 0;
	if (value > length) return length;
	return value;
}

void FocusEdit(int target, bool selectAll)
{
	if (target == FocusAddress)
	{
		if (g.focus != FocusAddress) g.address = DisplayPath(g.path);
		g.addressCaret = (int)g.address.size();
		g.addressAnchor = selectAll ? 0 : g.addressCaret;
		// 进入编辑态先从头显示整条路径，插入符还没动过，不许挪字。
		g.addressTextScroll = 0;
		g.addressTextScrollCaret = g.addressCaret;
	}
	else if (target == FocusSearch)
	{
		g.filterCaret = (int)g.filter.size();
		g.filterAnchor = g.filterCaret;
	}
	else if (target == FocusInline)
	{
		g.inlineCaret = (int)g.inlineText.size();
		g.inlineAnchor = g.inlineCaret;
	}
	g.focus = target;
	g.caretOn = true;
	g.composition.clear();
	UpdateImePosition();
	SyncCaretTimer();
	if (g.hwnd) InvalidateAll();
}

void BlurEdit()
{
	if (g.focus == FocusInline) CommitInline(true);
	g.focus = FocusNone;
	g.caretOn = false;
	g.composition.clear();
	SyncCaretTimer();
	if (g.hwnd) InvalidateAll();
}

static void AfterTextEdit()
{
	if (g.focus == FocusSearch)
	{
		ScheduleSearch();
		g.scrollY = 0;
		RequestVisibleThumbs();
	}
	// 标签备注/分组名的框是按标签行算好的，不能被列表那套宽高适配挪走（第 154、166 条）。
	// 以前这里只挡了 inlineTabRemark，分组名编辑一打字就被 FitInline* 挪到列表那边去。
	if (g.focus == FocusInline && !g.inlineTabRemark && !g.inlineTabGroup) FitInlineWidth();
	if (g.focus == FocusInline && !g.inlineTabRemark && !g.inlineTabGroup) FitInlineHeight();
	if (g.hwnd) InvalidateAll();
}

bool EditChar(wchar_t ch)
{
	std::wstring* buffer = EditBuffer();
	int* caret = EditCaretPtr();
	int* anchor = EditAnchorPtr();
	if (!buffer || !caret || !anchor) return false;
	if (ch < 32) return false;
	int start = 0;
	int end = 0;
	EditSelectionRange(start, end);
	if (start != end)
	{
		buffer->erase(start, end - start);
		*caret = start;
	}
	*caret = EditNormalize(*caret, (int)buffer->size());
	buffer->insert(buffer->begin() + *caret, ch);
	*caret += 1;
	*anchor = *caret;
	g.caretOn = true;
	AfterTextEdit();
	UpdateImePosition();
	return true;
}

void EditPaste()
{
	std::wstring* buffer = EditBuffer();
	int* caret = EditCaretPtr();
	int* anchor = EditAnchorPtr();
	if (!buffer || !caret || !anchor) return;
	std::wstring text = GetClipboardText();
	for (wchar_t& ch : text)
	{
		if (ch == L'\r' || ch == L'\n') ch = L' ';
	}
	if (text.empty()) return;
	int start = 0;
	int end = 0;
	EditSelectionRange(start, end);
	buffer->erase(start, end - start);
	*caret = start;
	*caret = EditNormalize(*caret, (int)buffer->size());
	buffer->insert(*caret, text);
	*caret += (int)text.size();
	*anchor = *caret;
	AfterTextEdit();
}

void EditCopy(bool cut)
{
	std::wstring* buffer = EditBuffer();
	int* caret = EditCaretPtr();
	int* anchor = EditAnchorPtr();
	if (!buffer || !caret || !anchor) return;
	int start = 0;
	int end = 0;
	EditSelectionRange(start, end);
	if (start == end)
	{
		if (cut) return;
		start = 0;
		end = (int)buffer->size();
	}
	if (start == end) return;
	SetClipboardText(buffer->substr(start, end - start));
	if (!cut) return;
	buffer->erase(start, end - start);
	*caret = start;
	*anchor = start;
	AfterTextEdit();
}

void EditSelectAll()
{
	std::wstring* buffer = EditBuffer();
	int* caret = EditCaretPtr();
	int* anchor = EditAnchorPtr();
	if (!buffer || !caret || !anchor) return;
	*anchor = 0;
	*caret = (int)buffer->size();
	g.caretOn = true;
	if (g.focus == FocusInline) UpdateImePosition();
	if (g.hwnd) InvalidateAll();
}

static int EditCaretAtPoint(POINT pt)
{
	std::wstring* buffer = EditBuffer();
	if (!buffer) return 0;
	RECT text = EditTextRect();
	HDC dc = GetDC(g.hwnd);
	if (!dc) return (int)buffer->size();

	if (InlineMultiline())
	{
		std::vector<IconLabelLine> lines = IconLabelLayout(dc, *buffer, text.right - text.left, 0, false);
		if (lines.empty())
		{
			ReleaseDC(g.hwnd, dc);
			return 0;
		}
		int lineHeight = IconLabelLineHeight(dc);
		int lineIndex = 0;
		if (lineHeight > 0 && pt.y > text.top)
			lineIndex = (pt.y - text.top) / lineHeight;
		if (lineIndex < 0) lineIndex = 0;
		if (lineIndex >= (int)lines.size()) lineIndex = (int)lines.size() - 1;
		const IconLabelLine& line = lines[lineIndex];
		int x = pt.x - text.left;
		if (x <= 0)
		{
			ReleaseDC(g.hwnd, dc);
			return line.start;
		}

		HGDIOBJ oldFont = SelectObject(dc, g.fontUi);
		int width = 0;
		int result = line.end;
		for (int i = line.start; i < line.end; ++i)
		{
			SIZE size{};
			GetTextExtentPoint32W(dc, buffer->c_str() + i, 1, &size);
			if (x < width + size.cx / 2)
			{
				result = i;
				break;
			}
			width += size.cx;
		}
		SelectObject(dc, oldFont);
		ReleaseDC(g.hwnd, dc);
		return result;
	}

	if (pt.x <= text.left)
	{
		ReleaseDC(g.hwnd, dc);
		return 0;
	}
	HGDIOBJ oldFont = SelectObject(dc, g.fontUi);
	int x = pt.x - text.left;
	if (g.focus == FocusInline) x += InlineScroll(dc, text);
	else if (g.focus == FocusAddress) x += AddressTextScroll(dc, text);
	int width = 0;
	int result = (int)buffer->size();
	for (int i = 0; i < (int)buffer->size(); ++i)
	{
		SIZE size{};
		GetTextExtentPoint32W(dc, buffer->c_str() + i, 1, &size);
		if (x < width + size.cx / 2)
		{
			result = i;
			break;
		}
		width += size.cx;
	}
	SelectObject(dc, oldFont);
	ReleaseDC(g.hwnd, dc);
	return result;
}

void EditMouseDown(POINT pt)
{
	std::wstring* buffer = EditBuffer();
	int* caret = EditCaretPtr();
	int* anchor = EditAnchorPtr();
	if (!buffer || !caret || !anchor) return;
	int position = EditCaretAtPoint(pt);
	bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
	*caret = position;
	if (!shift) *anchor = position;
	g.caretOn = true;
	g.editDragging = true;
	if (g.hwnd)
	{
		SetCapture(g.hwnd);
		InvalidateAll();
	}
	UpdateImePosition();
}

void EditMouseMove(POINT pt)
{
	if (!g.editDragging) return;
	int* caret = EditCaretPtr();
	if (!caret) return;
	if (g.focus == FocusAddress)
	{
		// 拖选时字钉住不动，只有指针贴到编辑框左右边才一格一格地把视角挪过去。
		RECT text = EditTextRect();
		int step = S(16);
		int edge = S(6);
		int scroll = g.addressTextScroll;
		if (pt.x > text.right - edge) scroll += step;
		else if (pt.x < text.left + edge) scroll -= step;
		if (scroll < 0) scroll = 0;
		g.addressTextScroll = scroll;
		g.addressTextScrollCaret = -1;
	}
	*caret = EditCaretAtPoint(pt);
	g.caretOn = true;
	if (g.hwnd) InvalidateAll();
	UpdateImePosition();
}

void EditMouseUp()
{
	if (!g.editDragging) return;
	g.editDragging = false;
	if (g.hwnd && GetCapture() == g.hwnd) ReleaseCapture();
}

bool EditKeyDown(WPARAM vk, bool ctrl, bool shift)
{
	std::wstring* buffer = EditBuffer();
	int* caret = EditCaretPtr();
	int* anchor = EditAnchorPtr();
	if (!buffer || !caret || !anchor) return false;

	if (vk == VK_F2 && g.focus == FocusInline && !g.inlineTabRemark && !g.inlineTabGroup)
	{
		EditSelectAll();
		return true;
	}
	if (vk == VK_ESCAPE)
	{
		if (g.focus == FocusInline)
		{
			CommitInline(false);
			return true;
		}
		if (g.focus == FocusSearch)
		{
			g.filter.clear();
			g.filterCaret = 0;
			g.filterAnchor = 0;
			ScheduleSearch();
			ClampScroll();
		}
		BlurEdit();
		return true;
	}
	if (vk == VK_RETURN)
	{
		// 搜索框和资源管理器一样不接"提交"：搜索是即时的，回车只吞掉，不动视图。
		if (g.focus == FocusSearch) return true;
		if (g.focus == FocusAddress) SubmitAddress();
		else CommitInline(true);
		return true;
	}
	if (ctrl && vk == 'A') { EditSelectAll(); return true; }
	if (ctrl && vk == 'C') { EditCopy(false); return true; }
	if (ctrl && vk == 'X') { EditCopy(true); return true; }
	if (ctrl && vk == 'V') { EditPaste(); return true; }
	if (ctrl && vk == VK_INSERT) { EditCopy(false); return true; }
	if (shift && vk == VK_INSERT) { EditPaste(); return true; }
	if (shift && vk == VK_DELETE) { EditCopy(true); return true; }
	if (ctrl) return true;

	int start = 0;
	int end = 0;
	EditSelectionRange(start, end);
	bool hasSelection = start != end;

	if (vk == VK_BACK)
	{
		if (hasSelection)
		{
			buffer->erase(start, end - start);
			*caret = start;
			*anchor = start;
			AfterTextEdit();
			UpdateImePosition();
		}
		else if (*caret > 0)
		{
			buffer->erase(*caret - 1, 1);
			*caret -= 1;
			*anchor = *caret;
			AfterTextEdit();
			UpdateImePosition();
		}
		return true;
	}
	if (vk == VK_DELETE)
	{
		if (hasSelection)
		{
			buffer->erase(start, end - start);
			*caret = start;
			*anchor = start;
			AfterTextEdit();
			UpdateImePosition();
		}
		else if (*caret < (int)buffer->size())
		{
			buffer->erase(*caret, 1);
			AfterTextEdit();
		}
		return true;
	}
	if (InlineMultiline() && (vk == VK_UP || vk == VK_DOWN))
	{
		RECT text = EditTextRect();
		HDC dc = GetDC(g.hwnd);
		if (dc)
		{
			std::vector<IconLabelLine> lines = IconLabelLayout(dc, *buffer, text.right - text.left, 0, false);
			if (!lines.empty())
			{
				int lineIndex = InlineLineIndexAt(dc, text, *caret);
				int column = *caret - lines[lineIndex].start;
				if (vk == VK_UP && lineIndex > 0) --lineIndex;
				else if (vk == VK_DOWN && lineIndex + 1 < (int)lines.size()) ++lineIndex;
				int maxColumn = lines[lineIndex].end - lines[lineIndex].start;
				if (column > maxColumn) column = maxColumn;
				*caret = lines[lineIndex].start + column;
				if (!shift) *anchor = *caret;
				g.caretOn = true;
			}
			ReleaseDC(g.hwnd, dc);
		}
		UpdateImePosition();
		if (g.hwnd) InvalidateAll();
		return true;
	}
	if (vk == VK_LEFT)
	{
		if (hasSelection && !shift) *caret = start;
		else if (*caret > 0) *caret -= 1;
		if (!shift) *anchor = *caret;
		g.caretOn = true;
		UpdateImePosition();
		if (g.hwnd) InvalidateAll();
		return true;
	}
	if (vk == VK_RIGHT)
	{
		if (hasSelection && !shift) *caret = end;
		else if (*caret < (int)buffer->size()) *caret += 1;
		if (!shift) *anchor = *caret;
		g.caretOn = true;
		UpdateImePosition();
		if (g.hwnd) InvalidateAll();
		return true;
	}
	if (vk == VK_HOME)
	{
		int oldCaret = *caret;
		*caret = 0;
		if (InlineMultiline())
		{
			RECT text = EditTextRect();
			HDC dc = GetDC(g.hwnd);
			if (dc)
			{
				std::vector<IconLabelLine> lines = IconLabelLayout(dc, *buffer, text.right - text.left, 0, false);
				int lineIndex = InlineLineIndexAt(dc, text, oldCaret);
				if (lineIndex >= 0 && lineIndex < (int)lines.size()) *caret = lines[lineIndex].start;
				ReleaseDC(g.hwnd, dc);
			}
		}
		if (!shift) *anchor = *caret;
		g.caretOn = true;
		UpdateImePosition();
		if (g.hwnd) InvalidateAll();
		return true;
	}
	if (vk == VK_END)
	{
		int oldCaret = *caret;
		*caret = (int)buffer->size();
		if (InlineMultiline())
		{
			RECT text = EditTextRect();
			HDC dc = GetDC(g.hwnd);
			if (dc)
			{
				std::vector<IconLabelLine> lines = IconLabelLayout(dc, *buffer, text.right - text.left, 0, false);
				int lineIndex = InlineLineIndexAt(dc, text, oldCaret);
				if (lineIndex >= 0 && lineIndex < (int)lines.size()) *caret = lines[lineIndex].end;
				ReleaseDC(g.hwnd, dc);
			}
		}
		if (!shift) *anchor = *caret;
		g.caretOn = true;
		UpdateImePosition();
		if (g.hwnd) InvalidateAll();
		return true;
	}
	if (shift) return true;
	return true;
}

void UpdateImePosition()
{
	if (g.focus == FocusNone || !g.hwnd) return;
	RECT rect = EditTextRect();
	std::wstring* buffer = EditBuffer();
	int* caret = EditCaretPtr();
	if (!buffer || !caret) return;

	HDC dc = GetDC(g.hwnd);
	int offset = TextCaretX(dc, *buffer, *caret, g.fontUi);
	int top = rect.top + S(6);
	if (InlineMultiline())
	{
		POINT caretPoint{ rect.left, rect.top };
		int lineIndex = 0;
		InlineCaretPoint(dc, rect, *caret, caretPoint, lineIndex);
		offset = caretPoint.x - rect.left;
		top = caretPoint.y;
	}
	else if (g.focus == FocusInline)
	{
		offset -= InlineScroll(dc, rect);
	}
	if (offset < 0) offset = 0;
	ReleaseDC(g.hwnd, dc);

	POINT point{ rect.left + offset, top };
	ClientToScreen(g.hwnd, &point);

	HIMC context = ImmGetContext(g.hwnd);
	if (!context) return;
	COMPOSITIONFORM composition{};
	composition.dwStyle = CFS_POINT;
	composition.ptCurrentPos = point;
	ImmSetCompositionWindow(context, &composition);
	CANDIDATEFORM candidate{};
	candidate.dwIndex = 0;
	candidate.dwStyle = CFS_CANDIDATEPOS;
	candidate.ptCurrentPos = point;
	ImmSetCandidateWindow(context, &candidate);
	ImmReleaseContext(g.hwnd, context);
}

// ---------------------------------------------------------------------------
//  Inline editor
// ---------------------------------------------------------------------------

void BeginRename(int entryIndex)
{
	if (entryIndex < 0 || entryIndex >= (int)g.entries.size()) return;
	int vi = VisibleAt(entryIndex);
	if (vi < 0) return;

	// 名称框必须整块落在列表可视区里：超大图标的最后一行名称本来就贴着列表下沿，
	// 编辑框再往下画就被状态栏盖住了（第 113 条）。
	EnsureVisible(vi);

	RECT name = NameRect(vi);
	RECT list = ListRect();

	if (IconViewMode())
	{
		RECT item = ItemRect(vi);
		int lineHeight = IconLabelLineHeight();
		g.inlineAnchorX = item.left + (item.right - item.left) / 2;
		g.inlineRect = RECT{ item.left + S(2), name.top, item.right - S(2),
			(std::min)((int)name.bottom, (int)(name.top + lineHeight + S(6))) };
	}
	else
	{
		g.inlineAnchorX = 0;
		g.inlineRect = RECT{ name.left - S(4), name.top + S(1), name.left + S(240), name.bottom - S(1) };
		int maxRight = list.right - ListScrollW() - S(12);
		if (g.inlineRect.right > maxRight) g.inlineRect.right = maxRight;
	}

	// 保险：不管上面哪种视图，一律夹进列表区域（底部留 2px 呼吸），
	// 高度不够时整体往上提，绝不越过列表下边进入状态栏。
	{
		int limitTop = list.top + S(2);
		int limitBottom = list.bottom - S(2);
		int height = g.inlineRect.bottom - g.inlineRect.top;
		if (height > limitBottom - limitTop) height = limitBottom - limitTop;
		if (g.inlineRect.bottom > limitBottom) g.inlineRect.bottom = limitBottom;
		g.inlineRect.top = g.inlineRect.bottom - height;
		if (g.inlineRect.top < limitTop)
		{
			g.inlineRect.top = limitTop;
			g.inlineRect.bottom = limitTop + height;
		}
	}

	g.inlineOpen = true;
	g.inlineNewFolder = false;
	// 改名走的是文件名这条路：备注/分组名的标记必须清掉，否则提交时会写错对象。
	g.inlineTabRemark = false;
	g.inlineTabGroup = false;
	g.inlineTarget = entryIndex;
	g.inlineText = g.entries[entryIndex].name;
	g.inlineCaret = (int)g.inlineText.size();
	if (!g.entries[entryIndex].isDir)
	{
		// Windows 重命名时只选中主文件名，扩展名保留不选；以点开头的文件视为无扩展名。
		size_t dot = g.inlineText.find_last_of(L'.');
		if (dot != std::wstring::npos && dot > 0 && dot + 1 < g.inlineText.size())
			g.inlineCaret = (int)dot;
	}
	g.inlineAnchor = 0;
	g.focus = FocusInline;
	g.caretOn = true;
	SyncCaretTimer();
	FitInlineWidth();
	FitInlineHeight();
	UpdateImePosition();
	if (g.hwnd) InvalidateAll();
}

void BeginTabRemark(int index)
{
	if (index < 0 || index >= (int)g.tabs.size()) return;
	if (g.inlineOpen) CommitInline(true);
	const int row = SidebarRowOfTab(index);
	if (row < 0) return;   // 组被折叠起来：这一行根本不在屏幕上
	RECT box = SidebarItemRect(row);
	int left = box.left + S(8);
	int right = box.right - S(28);
	if (right - left < S(80)) right = left + S(80);
	g.inlineRect = RECT{ left, box.top + S(3), right, box.bottom - S(3) };
	g.inlineAnchorX = 0;
	g.inlineOpen = true;
	g.inlineNewFolder = false;
	g.inlineTabRemark = true;
	g.inlineTabGroup = false;
	g.inlineTarget = index;
	g.inlineText = g.tabs[index].remark;
	g.inlineCaret = (int)g.inlineText.size();
	// 有备注时整段选中：直接打字就是替换，退格一次就清空。
	g.inlineAnchor = 0;
	g.focus = FocusInline;
	g.caretOn = true;
	g.composition.clear();
	SyncCaretTimer();
	UpdateImePosition();
	if (g.hwnd) InvalidateAll();
}

// 分组名编辑（第 166 条）：和标签备注共用同一个内联框，只是提交时写进 g.tabGroups。
void BeginTabGroupRename(int groupIndex)
{
	if (groupIndex < 0 || groupIndex >= (int)g.tabGroups.size()) return;
	if (g.inlineOpen) CommitInline(true);
	const int row = SidebarRowOfGroup(groupIndex);
	if (row < 0) return;   // 组被折叠/关掉了：没有可编辑的那一行
	RECT box = SidebarItemRect(row);
	int left = box.left + S(26);
	int right = box.right - S(8);
	if (right - left < S(80)) right = left + S(80);
	g.inlineRect = RECT{ left, box.top + S(3), right, box.bottom - S(3) };
	g.inlineAnchorX = 0;
	g.inlineOpen = true;
	g.inlineNewFolder = false;
	g.inlineTabRemark = false;
	g.inlineTabGroup = true;
	g.inlineTarget = groupIndex;
	g.inlineText = g.tabGroups[groupIndex].name;
	g.inlineCaret = (int)g.inlineText.size();
	g.inlineAnchor = 0;
	g.focus = FocusInline;
	g.caretOn = true;
	g.composition.clear();
	SyncCaretTimer();
	UpdateImePosition();
	if (g.hwnd) InvalidateAll();
}

void BeginNewFolder()
{
	std::wstring name = NextNewFolderName();
	std::wstring target = JoinPath(g.path, name);
	g.newFolderPath = target;
	if (!DoNewFolder(name))
	{
		g.newFolderPath.clear();
		return;
	}

	int index = -1;
	for (int i = 0; i < (int)g.entries.size(); ++i)
	{
		if (_wcsicmp(g.entries[i].path.c_str(), target.c_str()) == 0)
		{
			index = i;
			break;
		}
	}
	if (index < 0)
	{
		g.newFolderPath.clear();
		RebuildVisible();
		return;
	}

	SelectSingle(index);
	g.lead = index;
	g.anchor = index;
	BeginRename(index);
	g.inlineNewFolder = true;
	EnsureVisible(VisibleAt(index));
	if (g.hwnd) InvalidateAll();
}

void CommitInline(bool accept)
{
	if (!g.inlineOpen) return;
	const bool tabRemark = g.inlineTabRemark;
	const bool groupRename = g.inlineTabGroup;
	std::wstring text = Trim(g.inlineText);
	int target = g.inlineTarget;

	g.inlineOpen = false;
	g.inlineNewFolder = false;
	g.inlineTabRemark = false;
	g.inlineTabGroup = false;
	g.inlineTarget = -1;
	g.inlineText.clear();
	g.inlineCaret = 0;
	g.inlineAnchor = 0;
	g.focus = FocusNone;
	g.caretOn = false;
	g.composition.clear();
	SyncCaretTimer();

	// 分组名：空串不收（组名不能是空的），保留原名。
	if (groupRename)
	{
		if (accept && !text.empty() && target >= 0 && target < (int)g.tabGroups.size())
		{
			g.tabGroups[target].name = text;
			SaveSession();
		}
		if (g.hwnd) InvalidateAll();
		return;
	}
	// 标签备注：空串就是"清掉备注"，不碰文件夹名（第 154 条）。
	if (tabRemark)
	{
		if (accept && target >= 0 && target < (int)g.tabs.size())
		{
			g.tabs[target].remark = text;
			SaveSession();
		}
		if (g.hwnd) InvalidateAll();
		return;
	}
	if (accept && !text.empty())
	{
		DoRename(target, text);
	}
	if (!g.newFolderPath.empty())
	{
		g.newFolderPath.clear();
		RebuildVisible();
		ClampScroll();
		RequestVisibleThumbs();
	}
	if (g.hwnd) InvalidateAll();
}
