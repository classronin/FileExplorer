#include "platform/platform.h"
#include "core/model.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

uint64_t NowMs()
{
	return GetTickCount64();
}

