#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// Installs signature-verified runtime hooks so party companions do not trigger
// accidental dialogs when clicked in the world (e.g. during combat), and instead
// start dialog cleanly when left-clicked on their party portrait in the top-left HUD.
void CompanionQoLInit();
void CompanionQoLShutdown();

bool CompanionQoLIsActive();
