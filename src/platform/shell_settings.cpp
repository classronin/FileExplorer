#include "platform/platform.h"

#include <shlobj.h>

// 读取回收站“显示删除确认对话框”复选框。
// fNoConfirmRecycle == TRUE 表示不弹确认框（复选框未勾选）。
bool ShellConfirmRecycleDelete()
{
	SHELLFLAGSTATE state{};
	SHGetSettings(&state, SSF_NOCONFIRMRECYCLE);
	return state.fNoConfirmRecycle == FALSE;
}
