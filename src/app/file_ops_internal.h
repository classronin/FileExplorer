#pragma once
#include "core/model.h"

// file_ops.cpp 与 clipboard.cpp 共享的内部函数。
bool ShellFileOp(UINT function, const std::vector<std::wstring>& paths,
	const std::wstring& destination, FILEOP_FLAGS extraFlags = 0, bool* aborted = nullptr);
void MoveThumbCache(const std::wstring& oldPath, const std::wstring& newPath, bool directory);
void SetFileClipboard(const std::vector<std::wstring>& paths);
std::vector<std::wstring> ClipboardFileList();
