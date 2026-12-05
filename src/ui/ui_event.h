#pragma once
#include <windows.h>

// 输入分发（第 170 条）：照 Blender 的窗口管理结构做的一层最小实现。
// 依据：`source/blender/windowmanager/wm_event_system.hh` L47 的 `wmEventHandler`
// （`poll` 门卫 + `flag`）、L90 `wmEventHandler_UI`（`handle_fn` + `user_data`）、
// L1101 `wmOperatorType`（`exec`/`invoke`/`modal`），以及
// `intern/wm_event_system.cc` L3505–3565 `wm_handlers_do_intern`：
// 逐个 handler 先 poll，命中就调用，`WM_HANDLER_BLOCKING` 直接截断链。
//
// 本工程只有一条主窗口消息循环，所以这里只保留三样东西：
//   1. 事件（UiEvent）—— 谁都能读，但不含任何控件语义；
//   2. 处理器（UiHandler）—— 声明"我关心哪个区域的哪种事件"，poll 决定这次算不算；
//   3. 链（UiDispatch）—— 按 kind + region 过滤，按优先级跑，blocking 截断。
// 控件自己不解析 WM_*，窗口层也不解析控件内部坐标：窗口层只把消息翻译成 UiEvent 交出去。

enum UiEventKind
{
	UiEvNone = 0,
	UiEvMouseMove,
	UiEvLeftDown,
	UiEvLeftUp,
	UiEvDoubleClick,
	UiEvRightUp,
	UiEvWheel,
	UiEvKeyDown,
};

// 区域（Blender 的 ScrArea / ARegion）：一个区域一条链，互不知情。
enum UiRegionKind
{
	UiRegionNone = 0,
	UiRegionSidebar = 1,
};

struct UiEvent
{
	UiEventKind kind = UiEvNone;
	UiRegionKind region = UiRegionNone;
	POINT pt{ 0, 0 };        // 客户区坐标
	int wheelDelta = 0;      // 1/120 格，UiEvWheel 用
	UINT key = 0;            // UiEvKeyDown 用
	bool ctrl = false;
	bool shift = false;
	bool alt = false;
	// 物理左键状态：模态拖动只认它，不认 wParam（wParam 在捕获丢失时是假的）。
	bool leftDown = false;
	HWND hwnd = nullptr;
};

struct UiHandler
{
	const char* name;                  // 调试/文档用，只读
	UiEventKind kind;
	UiRegionKind region;
	int priority;                      // 大的先跑
	bool blocking;                     // 吃掉事件后是否截断链
	bool (*poll)(const UiEvent&);      // 门卫；nullptr = 永远算数
	bool (*handle)(const UiEvent&);    // 返回 true 表示消费了这次事件
};

void UiRegisterHandler(const UiHandler& handler);
// 跑完该 kind + region 的整条链；返回事件是否被消费。
bool UiDispatch(const UiEvent& event);
int UiHandlerCount();
