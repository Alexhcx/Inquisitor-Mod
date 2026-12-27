#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// Patches a single entry in the Import Address Table (IAT) of targetModule.
// Returns true on success and stores the previous function pointer in *outOriginal.
bool PatchIAT(HMODULE targetModule,
              const char* importDllName,
              const char* funcName,
              void* hookFunc,
              void** outOriginal);
