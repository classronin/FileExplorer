#pragma once
#include "core/model.h"

// file_ops.cpp 与 clipboard.cpp 共享的内部函数。
bool ShellFileOp(UINT function, const std::vector<std::wstring>& paths,
	const std::wstring& destination, FILEOP_FLAGS extraFlags = 0, bool* aborted = nullptr);
void MoveThumbCache(const std::wstring& oldPath, const std::wstring& newPath, bool directory);
// 路径比较（大小写不敏感、/ 与 \ 等价、忽略末尾 \）。
bool SamePathText(const std::wstring& left, const std::wstring& right);
void SetFileClipboard(const std::vector<std::wstring>& paths, bool cut = false);
std::vector<std::wstring> ClipboardFileList();
