#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "d3d8_types.h"
#include "hud_overlay.h"

void D3D8HooksInit();
void D3D8HooksShutdown();

// Called from exported Direct3DCreate8 after invoking the real system Direct3DCreate8
void D3D8HooksAttachToInterface(void* pD3D8);

// Triggers immediate full leak report dump (D3D8 + Heap/VirtualAlloc)
void D3D8HooksDumpFullReport(const char* reason, bool isExitReport = false);

D3D8StatsSnapshot D3D8HooksGetStats();
