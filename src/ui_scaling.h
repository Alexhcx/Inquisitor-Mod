#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

struct UIScalingState {
    bool  active = false;
    int   screenWidth = 0;
    int   screenHeight = 0;
    int   logicalWidth = 0;
    int   logicalHeight = 0;
    float scaleFactor = 1.0f;
};

// Installs signature-verified runtime hooks on UI::OnResize (0x00568A10)
// and UI::ScreenToUI gameplay branch (0x0056FCA2) for automatic widescreen UI scaling.
void UIScalingInit();
void UIScalingShutdown();

bool UIScalingIsActive();
UIScalingState UIScalingGetState();
void UIScalingOnPresent(void* pDevice);
