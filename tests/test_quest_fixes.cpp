#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include "../src/quest_fixes.h"
#include "../src/config.h"
#include "../src/logger.h"

// Stub globals/loggers for standalone unit testing
ModConfig g_config;
void LogInfo(const char*, ...) {}
void LogWarn(const char*, ...) {}
void LogError(const char*, ...) {}

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("[FAIL] %s\n", msg); } \
} while (0)

static void CheckSanitize(const wchar_t* input, const wchar_t* expected, const char* msg) {
    wchar_t buf[512] = {};
    wcsncpy_s(buf, 512, input, _TRUNCATE);
    bool changed = QuestFixesSanitizeScriptW(buf, 512);
    if (changed && wcscmp(buf, expected) == 0) {
        g_pass++;
    } else {
        g_fail++;
        printf("[FAIL] %s\n  got:  %ls\n  want: %ls\n", msg, buf, expected);
    }
}

int main() {
    printf("=== Quest, Dialog & Map Script Fixes Unit Tests ===\n");

    // 1. Quest ID remapping for Paladin, Thief, Priest, and Notes.txt protection
    CHECK(strcmp(QuestFixesRemapQuestId("VypatrejVrahaKrale", QuestHeroClass::Paladin, false), "VypatrejVrahaKrale_pal") == 0,
          "Paladin Act 3 King Murder remaps to _pal");
    CHECK(strcmp(QuestFixesRemapQuestId("OdhalVojakaHarpha", QuestHeroClass::Paladin, false), "OdhalVojakaHarpha_pal") == 0,
          "Paladin Act 2 Harph remaps to _pal");
    CHECK(strcmp(QuestFixesRemapQuestId("KdoUkradlMonstranci", QuestHeroClass::Paladin, false), "KdoUkradlMonstranci_pal") == 0,
          "Paladin Act 1 Monstrance remaps to _pal");

    CHECK(strcmp(QuestFixesRemapQuestId("VypatrejVrahaKrale", QuestHeroClass::Thief, false), "VypatrejVrahaKrale_thi") == 0,
          "Thief Act 3 King Murder remaps to _thi");
    CHECK(strcmp(QuestFixesRemapQuestId("OdhalVojakaHarpha", QuestHeroClass::Thief, false), "OdhalVojakaHarpha_thi") == 0,
          "Thief Act 2 Harph remaps to _thi");
    CHECK(strcmp(QuestFixesRemapQuestId("KdoUkradlMonstranci", QuestHeroClass::Thief, false), "KdoUkradlMonstranci_thi") == 0,
          "Thief Act 1 Monstrance remaps to _thi");

    CHECK(strcmp(QuestFixesRemapQuestId("VypatrejVrahaKrale", QuestHeroClass::Priest, false), "VypatrejVrahaKrale") == 0,
          "Priest keeps bare quest ID");
    CHECK(strcmp(QuestFixesRemapQuestId("KdoUkradlMonstranci", QuestHeroClass::Paladin, true), "KdoUkradlMonstranci") == 0,
          "Notes.txt eval does NOT leak Priest self-arrest warrants to Paladin");
    CHECK(strcmp(QuestFixesRemapQuestId("OdhalVojakaHarpha", QuestHeroClass::Thief, true), "OdhalVojakaHarpha") == 0,
          "Notes.txt eval does NOT leak Priest self-execution warrants to Thief");
    CHECK(strcmp(QuestFixesRemapQuestId("DonesKatuRaubLektvar", QuestHeroClass::Paladin, false), "DonesLektvarRaub") == 0,
          "Hillbrandt Inquisitor typo quest ID remapped");
    CHECK(strcmp(QuestFixesRemapQuestId("DonesKatuRaubLektvar", QuestHeroClass::Priest, true), "DonesLektvarRaub") == 0,
          "Hillbrandt Inquisitor typo quest ID remapped even in note context");

    // 2. Script sanitizer tests (every single verified bug!)
    CheckSanitize(
        L"transferplayer dum_m3-kasarna_1patro 1083 5792; eod",
        L"transferplayer dum_m3-kasarna_1patro 1083 579; eod",
        "Paladin muceni_pal OOB Y=5792 fixed to 579");

    CheckSanitize(
        L"addbeing bandita07_luk 3080 11950;",
        L"addbeing bandita07_luk 3080 1195;",
        "alvaron_sz_pri OOB bandit archer Y=11950 fixed to 1195");

    CheckSanitize(
        L"if (_OdhalilUnosy = 1) then (_RowanMrtev = 1;)",
        L"if (_OdhalilUnosy == 1) then (_RowanMrtev = 1;)",
        "Rowan van Leerin single '=' fixed to '=='");

    CheckSanitize(
        L"if (isopen Socha0 & _rt1_socha0 == 1) then (playsound default_sound; _rt1_socha0 = 1;)",
        L"if (isopen Socha0 & _rt1_socha0 == 0) then (playsound default_sound; _rt1_socha0 = 1;)",
        "Royal Tomb 1 secret +4/+4 shrine guard inverted to == 0");

    CheckSanitize(
        L"NaToSeUzPtal03 = 1; giveitem FalesnyDopisBenthley; back 1",
        L"NaToSeUzPtal03 = 1; givenewitem FalesnyDopisBenthley; back 1",
        "Yulliette Heidrick missing letter giveitem -> givenewitem");

    CheckSanitize(
        L"giveitem klic052; addexp 500; PrvniDialog = 666; eod;",
        L"givenewitem klic052; addexp 500; PrvniDialog = 666; eod;",
        "Hulph treasure map giveitem -> givenewitem");

    CheckSanitize(
        L"didquest KdoUkradlMonstranci & noted Jeanette01 !noted ZatkniBrookwelta",
        L"didquest KdoUkradlMonstranci & noted Jeanette01 & !noted ZatkniBrookwelta",
        "Notes.txt ZatkniBrookwelta2 missing '&' fixed");

    CheckSanitize(
        L"didquest KdoUkradlMonstranci & noted Yulliette02 & noted Pasque02 & noted Indukce03 & !noted Yulliette01",
        L"didquest KdoUkradlMonstranci & noted Yulliette02 & noted Pasque02 & !noted Yulliette01",
        "Notes.txt ZatkniRoberta2 nonexistent Indukce03 removed");

    CheckSanitize(
        L"noted Letti01 & !noted ZatkniVcelacora",
        L"noted Letti01 & !noted ZatkniVelacora",
        "Notes.txt ZatkniVelacora2 typo fixed");

    CheckSanitize(
        L"didquest KdoUkradlMonstranci & noted Brooks01 & !noted ZatkniLarsena2",
        L"didquest KdoUkradlMonstranci & noted Brooks01 & !noted ZatkniLarsena",
        "Notes.txt ZatkniLarsena2 self-reference typo fixed");

    CheckSanitize(
        L"_NataliePryZavrazdena == 1",
        L"_NataliaPryZavrazdena == 1",
        "Darmont _NataliePryZavrazdena typo fixed");

    CheckSanitize(
        L"PrvniDialog == 1 & _HerbertiusMrtevv == 0",
        L"PrvniDialog == 1 & _HerbertiusMrtev == 0",
        "Paladin Romius _HerbertiusMrtevv typo fixed");

    CheckSanitize(
        L"_MluvilSDArviasem == 1",
        L"_MluvilSArviasem == 1",
        "Arvias Impostor _MluvilSDArviasem typo fixed");

    CheckSanitize(
        L"NaToSeUzPtal01 == 1 & noted Rumours03",
        L"NaToSeUzPtal01 == 1 & noted Rumour03",
        "Herbertius Rumours03 typo fixed");

    CheckSanitize(
        L"hasquest DonesKatuRaubLektvar & !didquest DonesKatuRaubLektvar",
        L"hasquest DonesLektvarRaub & !didquest DonesLektvarRaub",
        "Hillbrandt Inquisitor DonesKatuRaubLektvar fixed");

    CheckSanitize(
        L"noted Contemburry01 & (playerhasitem SkalpSkreta | playerhasitem HlavaSkretDustoj | playerhasitem HlavaSkretSaman | playerhasitem HlavaRashgar",
        L"noted Contemburry01 & (playerhasitem SkalpSkreta | playerhasitem HlavaSkretDustoj | playerhasitem HlavaSkretSaman | playerhasitem HlavaRashgar)",
        "Contemburry missing closing ')' fixed");

    // Idempotency check: running sanitizer twice on Contemburry must NOT add a second ')'
    {
        wchar_t b[256];
        wcsncpy_s(b, 256, L"noted Contemburry01 & (playerhasitem SkalpSkreta | playerhasitem HlavaSkretDustoj | playerhasitem HlavaSkretSaman | playerhasitem HlavaRashgar)", _TRUNCATE);
        CHECK(!QuestFixesSanitizeScriptW(b, 256), "Contemburry fix is idempotent (no double closing paren)");
    }

    CheckSanitize(
        L"NaToSeUzPtal101 == 0 & noted Balthazar01 & !noted ZatkniDownaye & !noted ZatkniDownaye2)",
        L"NaToSeUzPtal101 == 0 & noted Balthazar01 & !noted ZatkniDownaye & !noted ZatkniDownaye2",
        "Downay extra closing ')' removed");

    CheckSanitize(
        L"HracHodil > NPCTvrdi & HracHodil1 == 4 & HracHodil2 == 4)",
        L"HracHodil > NPCTvrdi & HracHodil1 == 4 & HracHodil2 == 4",
        "Burton/SalenaFlock extra closing ')' removed");

    // Clean script must remain untouched
    {
        wchar_t clean[128] = L"PrvniDialog == 0 & hasquest ZastavLaurencia";
        CHECK(!QuestFixesSanitizeScriptW(clean, 128), "Clean normal script is untouched");
    }

    printf("Result: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
