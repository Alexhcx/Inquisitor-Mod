#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

struct CameraZoomState {
    bool  enabled = false;
    bool  inGameplay = false;
    float targetZoom = 1.0f;
    float effectiveZoom = 1.0f;
    int   viewWidth = 0;
    int   viewHeight = 0;
    int   screenWidth = 0;
    int   screenHeight = 0;
    bool  showToast = false;
};

void CameraZoomInit();
void CameraZoomShutdown();
void CameraZoomFlushPersist();

// Subclasses the game's Win32 window so Ctrl + Mouse Wheel adjusts zoom cleanly.
void CameraZoomAttachWindow(HWND hwnd);
void CameraZoomDetachWindow();

// Called once per frame at IDirect3DDevice8::BeginScene (before MapView::Render).
// Polls keyboard hotkeys (+/-/Home/Numpad0) and applies target zoom to MapView::camRect.
void CameraZoomOnBeginScene();

// Adjusts zoom programmatically (thread-safe).
void CameraZoomAdjust(float delta);
void CameraZoomReset();

CameraZoomState CameraZoomGetState();
