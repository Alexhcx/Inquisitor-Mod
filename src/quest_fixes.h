#pragma once
#include <cstddef>
#include <cstdint>

enum class QuestHeroClass : uint8_t {
    Unknown = 0,
    Paladin = 1,
    Priest  = 2,
    Thief   = 3
};

struct QuestFixesStatus {
    bool findQuestHookApplied;
    bool noteCondGuardHookApplied;
    bool scriptSanitizerHookApplied;
};

// Pure-logic helpers (shared between live engine hooks and unit tests)

// Remaps broken/class-mismatched quest IDs passed to hasquest/didquest (FUN_00516c80).
// Preserves Priest-exclusive Notes.txt conditional warrants when inNoteCondEval == true.
const char* QuestFixesRemapQuestId(const char* questId,
                                   QuestHeroClass heroClass,
                                   bool inNoteCondEval);

// Sanitizes known buggy dialog/map/note script strings in-place (UTF-16LE).
// Returns true if one or more bugfixes were applied to buf.
bool QuestFixesSanitizeScriptW(wchar_t* buf, size_t cap);

void QuestFixesInit();
void QuestFixesShutdown();
QuestFixesStatus QuestFixesGetStatus();
