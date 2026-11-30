#pragma once
#include "filesystem/filesystem.h"

#include <string>
#include <vector>

// worker 拆成 queue / scan / thumb / search 四个实现文件后共享的内部符号。

struct ScanResult
{
	uint64_t generation = 0;
	std::wstring path;
	std::vector<Entry> entries;
};

struct SearchResult
{
	uint64_t generation = 0;
	std::wstring path;
	std::wstring query;
	std::vector<Entry> entries;
};

struct DimensionResult
{
	std::wstring path;
	int width = 0;
	int height = 0;
	int durationSec = -1;
};

// 扫描与搜索共用一条工作线程：正在跑的递归搜索在大目录上要几秒到几十秒，
// 期间进入别的目录的扫描只能排队，列表就长时间空白。工作线程在循环里随时
// 用这两个判断自己是否已被更新的请求作废（同一 kind 内比较 generation）。
bool JobStale();
void SetLiveSearchGeneration(uint64_t generation);

bool MakeThumb(const std::wstring& path, int size, ThumbPayload& payload);
// 只查系统缩略图缓存（WTS_INCACHEONLY），不触发抽取。
bool MakeThumbCachedOnly(const std::wstring& path, int size, ThumbPayload& payload);
// 强制重新抽取（绕过系统缩略图缓存），目录内容变化后使用。
bool MakeThumbForced(const std::wstring& path, int size, ThumbPayload& payload);
void SearchDirectoryTree(const std::wstring& dir, const std::wstring& needle,
	const std::wstring& prefix, std::vector<Entry>& out, int depth);
