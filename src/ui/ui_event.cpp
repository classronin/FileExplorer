#include "ui/ui_event.h"

#include <algorithm>
#include <vector>

namespace
{
std::vector<UiHandler>& Chain()
{
	static std::vector<UiHandler> handlers;
	return handlers;
}
}

void UiRegisterHandler(const UiHandler& handler)
{
	if (!handler.handle) return;
	Chain().push_back(handler);
	// 稳定排序：同优先级按注册先后跑，注册顺序就是声明顺序。
	std::stable_sort(Chain().begin(), Chain().end(),
		[](const UiHandler& a, const UiHandler& b) { return a.priority > b.priority; });
}

bool UiDispatch(const UiEvent& event)
{
	if (event.kind == UiEvNone) return false;

	// 拷一份再跑：handler 在自己的回调里注册新 handler（弹层、模态操作符）也不会
	// 让这次遍历的迭代器失效。Blender 那边是同样的理由（modal handler 可能在循环里删除）。
	std::vector<UiHandler> handlers = Chain();
	bool consumed = false;
	for (const UiHandler& handler : handlers)
	{
		if (handler.kind != event.kind || handler.region != event.region) continue;
		if (handler.poll && !handler.poll(event)) continue;
		if (!handler.handle(event)) continue;
		consumed = true;
		if (handler.blocking) return true;
	}
	return consumed;
}

int UiHandlerCount()
{
	return (int)Chain().size();
}
