#include "game_config.h"
#include "sfall_config.h"

#include <stdio.h>
#include <string.h>

#include "db.h"
#include "dictionary.h"
#include "main.h"
#include "memory.h"
#include "platform_compat.h"

#include "rt/game/game_trace.h"

namespace fallout {

static void gameConfigResolvePath(const char* section, const char* key);

// ⚠️ A COMMAND-LINE VALUE ([section]key=value) IS FOR THIS RUN ONLY (Fallout 1 Realtime 2026-11-24, ported
// 2026-11-26). A self-played test sets MODS "Combat" Turn-based that way (run.js `cfg` lines and --cfg), and
// every save writes the WHOLE config: the first MODS close, fire-mode cycle, aimed-part bind or Preferences
// close would have made the test's value the folder's setting for every later run -- and the same for a player
// who launched with one. So each override is remembered with the value it hid, and a save writes that value in
// its place -- unless the game has changed the key since (then it is a choice made in the game, and it is kept).
#define GAME_CONFIG_MAX_OVERRIDES 32

typedef struct GameConfigOverride {
    char section[64];
    char key[64];
    char value[260]; // as the command line set it (read back from the config)
    char hidden[260]; // what it replaced
    bool hadHidden; // false: the key did not exist before the command line added it
} GameConfigOverride;

static GameConfigOverride gGameConfigOverrides[GAME_CONFIG_MAX_OVERRIDES];
static int gGameConfigOverrideCount = 0;

// Finds every [section]key=value argument the way configParseCommandLineArguments reads them, and records what
// the config holds for that key before the override lands.
static void gameConfigNoteOverrides(int argc, char** argv)
{
    gGameConfigOverrideCount = 0;
    for (int arg = 0; arg < argc && gGameConfigOverrideCount < GAME_CONFIG_MAX_OVERRIDES; arg++) {
        const char* open = strchr(argv[arg], '[');
        if (open == nullptr) {
            continue;
        }
        const char* close = strchr(open + 1, ']');
        const char* equals = close != nullptr ? strchr(close + 1, '=') : nullptr;
        if (close == nullptr || equals == nullptr) {
            continue;
        }

        GameConfigOverride* o = &(gGameConfigOverrides[gGameConfigOverrideCount]);
        size_t sectionLen = (size_t)(close - (open + 1));
        // The key, trimmed as configParseKeyValue trims it.
        const char* keyStart = close + 1;
        const char* keyEnd = equals;
        while (keyStart < keyEnd && (*keyStart == ' ' || *keyStart == '\t')) {
            keyStart++;
        }
        while (keyEnd > keyStart && (keyEnd[-1] == ' ' || keyEnd[-1] == '\t')) {
            keyEnd--;
        }
        size_t keyLen = (size_t)(keyEnd - keyStart);
        if (sectionLen == 0 || sectionLen >= sizeof(o->section) || keyLen == 0 || keyLen >= sizeof(o->key)) {
            continue;
        }
        memcpy(o->section, open + 1, sectionLen);
        o->section[sectionLen] = '\0';
        memcpy(o->key, keyStart, keyLen);
        o->key[keyLen] = '\0';

        char* hidden = nullptr;
        o->hadHidden = configGetString(&gGameConfig, o->section, o->key, &hidden) && hidden != nullptr;
        snprintf(o->hidden, sizeof(o->hidden), "%s", o->hadHidden ? hidden : "");
        o->value[0] = '\0';
        gGameConfigOverrideCount++;
    }
}

// After configParseCommandLineArguments: what each override became.
static void gameConfigReadOverrides()
{
    for (int i = 0; i < gGameConfigOverrideCount; i++) {
        GameConfigOverride* o = &(gGameConfigOverrides[i]);
        char* now = nullptr;
        if (configGetString(&gGameConfig, o->section, o->key, &now) && now != nullptr) {
            snprintf(o->value, sizeof(o->value), "%s", now);
        }
    }
}

bool gameConfigSetRunOnly(const char* sectionKey, const char* key, const char* value)
{
    if (sectionKey == nullptr || key == nullptr || value == nullptr) {
        return false;
    }
    for (int i = 0; i < gGameConfigOverrideCount; i++) {
        GameConfigOverride* o = &(gGameConfigOverrides[i]);
        // The config's own key comparison (dictionaryGetIndexByKey): case-blind.
        if (compat_stricmp(o->section, sectionKey) == 0 && compat_stricmp(o->key, key) == 0) {
            return false;
        }
    }
    if (gGameConfigOverrideCount >= GAME_CONFIG_MAX_OVERRIDES || strlen(sectionKey) >= sizeof(gGameConfigOverrides[0].section)
        || strlen(key) >= sizeof(gGameConfigOverrides[0].key)) {
        return false; // not one the save could hold back: not set at all
    }

    GameConfigOverride* o = &(gGameConfigOverrides[gGameConfigOverrideCount]);
    snprintf(o->section, sizeof(o->section), "%s", sectionKey);
    snprintf(o->key, sizeof(o->key), "%s", key);
    char* hidden = nullptr;
    o->hadHidden = configGetString(&gGameConfig, sectionKey, key, &hidden) && hidden != nullptr;
    snprintf(o->hidden, sizeof(o->hidden), "%s", o->hadHidden ? hidden : "");
    if (!configSetString(&gGameConfig, sectionKey, key, value)) {
        return false;
    }
    char* now = nullptr;
    snprintf(o->value, sizeof(o->value), "%s",
        configGetString(&gGameConfig, sectionKey, key, &now) && now != nullptr ? now : value);
    gGameConfigOverrideCount++;
    return true;
}

// Removes a key the command line added (there was nothing for it to hide).
static void gameConfigRemoveKey(const char* sectionKey, const char* key)
{
    int sectionIndex = dictionaryGetIndexByKey(&gGameConfig, sectionKey);
    if (sectionIndex == -1) {
        return;
    }
    ConfigSection* section = (ConfigSection*)gGameConfig.entries[sectionIndex].value;
    int index = dictionaryGetIndexByKey(section, key);
    if (index == -1) {
        return;
    }
    char** value = (char**)section->entries[index].value;
    internal_free(*value);
    *value = nullptr;
    dictionaryRemoveValue(section, key);
}

// The write itself, with every override still in force swapped for what it hid and put back after.
static bool gameConfigWriteWithoutOverrides()
{
    bool swapped[GAME_CONFIG_MAX_OVERRIDES];
    for (int i = 0; i < gGameConfigOverrideCount; i++) {
        GameConfigOverride* o = &(gGameConfigOverrides[i]);
        char* now = nullptr;
        swapped[i] = configGetString(&gGameConfig, o->section, o->key, &now) && now != nullptr
            && strcmp(now, o->value) == 0;
        if (!swapped[i]) {
            continue;
        }
        if (o->hadHidden) {
            configSetString(&gGameConfig, o->section, o->key, o->hidden);
        } else {
            gameConfigRemoveKey(o->section, o->key);
        }
    }

    bool ok = configWrite(&gGameConfig, gGameConfigFilePath, false);

    // What stayed out of the file, for a test to see (a Turn-based run's realtime_combat=0): one
    // key:run=<this run's value>:file=<what the file got, - for no line> per override.
    char held[256];
    held[0] = '\0';
    for (int i = 0; i < gGameConfigOverrideCount; i++) {
        if (swapped[i]) {
            GameConfigOverride* o = &(gGameConfigOverrides[i]);
            configSetString(&gGameConfig, o->section, o->key, o->value);
            size_t len = strlen(held);
            snprintf(held + len, sizeof(held) - len, "%s%s:run=%s:file=%s", len != 0 ? " " : "", o->key, o->value,
                o->hadHidden ? o->hidden : "-");
        }
    }
    if (held[0] != '\0') {
        trace_event(TRACE_FLOW, "cfg-save", "held %s", held);
    }

    return ok;
}

// A flag indicating if [gGameConfig] was initialized.
//
// 0x5186D0
bool gGameConfigInitialized = false;

// fallout2.cfg
//
// 0x58E950
Config gGameConfig;

// NOTE: There are additional 4 bytes following this array at 0x58EA7C, which
// probably means it's size is 264 bytes.
//
// 0x58E978
char gGameConfigFilePath[COMPAT_MAX_PATH];

// Inits main game config.
//
// [isMapper] is a flag indicating whether we're initing config for a main
// game, or a mapper. This value is `false` for the game itself.
//
// [argc] and [argv] are command line arguments. The engine assumes there is
// at least 1 element which is executable path at index 0. There is no
// additional check for [argc], so it will crash if you pass NULL, or an empty
// array into [argv].
//
// The executable path from [argv] is used resolve path to `fallout2.cfg`,
// which should be in the same folder. This function provide defaults if
// `fallout2.cfg` is not present, or cannot be read for any reason.
//
// Finally, this function merges key-value pairs from [argv] if any, see
// [configParseCommandLineArguments] for expected format.
//
// 0x444570
bool gameConfigInit(bool isMapper, int argc, char** argv)
{
    if (gGameConfigInitialized) {
        return false;
    }

    if (!configInit(&gGameConfig)) {
        return false;
    }

    // Initialize defaults.
    configSetString(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_EXECUTABLE_KEY, "game");
    configSetString(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_DAT_KEY, "master.dat");
    configSetString(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, "data");
    configSetString(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_CRITTER_DAT_KEY, "critter.dat");
    configSetString(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_CRITTER_PATCHES_KEY, "data");
    configSetString(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, ENGLISH);
    configSetInt(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_SCROLL_LOCK_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_INTERRUPT_WALK_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_ART_CACHE_SIZE_KEY, 8);
    configSetInt(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_COLOR_CYCLING_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_HASHING_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_SPLASH_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_FREE_SPACE_KEY, 20480);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_GAME_DIFFICULTY_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_DIFFICULTY_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_VIOLENCE_LEVEL_KEY, 3);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_TARGET_HIGHLIGHT_KEY, 2);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_ITEM_HIGHLIGHT_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_LOOKS_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_MESSAGES_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_TAUNTS_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_LANGUAGE_FILTER_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_RUNNING_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_SUBTITLES_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_SPEED_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_PLAYER_SPEED_KEY, 0);
    // Realtime build: our levers' defaults, copied from fallout1-ce gconfig.cc (keep in step).
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_ANIM_SPEED_KEY, 1.0);
    // ⚠️ THE TUNED BALANCE (synced 2026-10-10). The realtime levers below were tuned in play, but
    // only ever in his own build/Release/fallout.cfg -- these defaults were still the first-pass
    // numbers, so the first release build (a fresh cfg) attacked at base 1.0 / factor 0.09, the
    // pairing he had already called "moc rychlé" in August. Every value here must match what he
    // plays; when a lever is retuned in his cfg, bring it here too. See balance-schemes.
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_MOVE_SPEED_KEY, 1.3);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_WEAPON_SWAP_STAT_FACTOR_KEY, 0.09);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_ANIM_ATTACK_STAT_FACTOR_KEY, 0.09);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_AP_REGEN_KEY, 0.666667);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_AP_REGEN_AGILITY_FACTOR_KEY, 0.05);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_ATTACK_COOLDOWN_BASE_KEY, 2.6);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_ATTACK_COOLDOWN_STAT_FACTOR_KEY, 0.12);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_RUN_AP_COST_KEY, 8.0);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_RUN_AP_ENDURANCE_FACTOR_KEY, 0.4);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_RUN_RESUME_AP_KEY, 3);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_WALK_AP_COST_KEY, 2.0);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_REGEN_NEAR_MULT_KEY, 1.2); // 1.4 until 2026-11-17 (his „zkusme 1,2“)
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_REGEN_FAR_MULT_KEY, 1.0); // 0.6 until 2026-11-18, 0.8 until 2026-11-19 (his „dej mi 1.2 a 1“)
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_REGEN_FALLOFF_TILES_KEY, 12);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_REGEN_NEAR_MULT_MOVING_KEY, 0.4);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_REGEN_FAR_MULT_MOVING_KEY, 0.7);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_REGEN_MOVING_NPC_KEY, 0);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_SPEED_AP_MAX_KEY, 2.0);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_FLINCH_DT_FACTOR_KEY, 2.0);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_SEQ_INITIATIVE_POWER_KEY, 2.0);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_INITIATIVE_SPAN_KEY, 1.0);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_POST_DIALOG_GRACE_KEY, 1.5);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_KNOCKDOWN_DWELL_KEY, 1.7);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_ATTACK_COOLDOWN_SKILL_FACTOR_KEY, 0.15);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_SFX_BURST_DUCK_KEY, 0.0); // neutral since the sound rework: vanilla mixing
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_RANGED_POINT_HOLD_KEY, 2.0);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_GUARD_JOIN_AGGRESSION_KEY, 20);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_MEDIC_ENABLED_KEY, 1);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_MEDIC_HP_FRACTION_KEY, 0.5);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_MEDIC_ALLY_TILES_KEY, 3);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_MEDIC_COOLDOWN_KEY, 6.0);
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_REALTIME_COMBAT_KEY, 1); // MODS "Combat": Realtime
#ifdef FALLOUT_RELEASE
    // The public build records nothing unless asked (trace_log=1 in fallout2.cfg, for a bug report).
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_TRACE_LOG_KEY, 0);
#else
    configSetInt(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_TRACE_LOG_KEY, 1);
#endif
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_TEXT_BASE_DELAY_KEY, 3.5);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_TEXT_LINE_DELAY_KEY, 1.399994);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_BRIGHTNESS_KEY, 1.0);
    configSetDouble(&gGameConfig, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_MOUSE_SENSITIVITY_KEY, 1.0);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_INITIALIZE_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_DEVICE_KEY, -1);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_PORT_KEY, -1);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_IRQ_KEY, -1);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_DMA_KEY, -1);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_SOUNDS_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MUSIC_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_SPEECH_KEY, 1);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MASTER_VOLUME_KEY, 22281);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MUSIC_VOLUME_KEY, 22281);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_SNDFX_VOLUME_KEY, 22281);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_SPEECH_VOLUME_KEY, 22281);
    configSetInt(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_CACHE_SIZE_KEY, 448);
    configSetString(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MUSIC_PATH1_KEY, "sound\\music\\");
    configSetString(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MUSIC_PATH2_KEY, "sound\\music\\");
    configSetString(&gGameConfig, GAME_CONFIG_DEBUG_KEY, GAME_CONFIG_MODE_KEY, "environment");
    configSetInt(&gGameConfig, GAME_CONFIG_DEBUG_KEY, GAME_CONFIG_SHOW_TILE_NUM_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_DEBUG_KEY, GAME_CONFIG_SHOW_SCRIPT_MESSAGES_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_DEBUG_KEY, GAME_CONFIG_SHOW_LOAD_INFO_KEY, 0);
    configSetInt(&gGameConfig, GAME_CONFIG_DEBUG_KEY, GAME_CONFIG_OUTPUT_MAP_DATA_INFO_KEY, 0);

    if (isMapper) {
        configSetString(&gGameConfig, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_EXECUTABLE_KEY, "mapper");
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_OVERRIDE_LIBRARIAN_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_LIBRARIAN_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_USE_ART_NOT_PROTOS_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_REBUILD_PROTOS_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_FIX_MAP_OBJECTS_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_FIX_MAP_INVENTORY_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_IGNORE_REBUILD_ERRORS_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_SHOW_PID_NUMBERS_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_SAVE_TEXT_MAPS_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_RUN_MAPPER_AS_GAME_KEY, 0);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_DEFAULT_F8_AS_GAME_KEY, 1);
        configSetInt(&gGameConfig, GAME_CONFIG_MAPPER_KEY, GAME_CONFIG_SORT_SCRIPT_LIST_KEY, 0);
    }

    // CE: Detect alternative default music directory.
    char alternativeMusicPath[COMPAT_MAX_PATH];
    strcpy(alternativeMusicPath, "data\\sound\\music\\*.acm");
    compat_windows_path_to_native(alternativeMusicPath);
    compat_resolve_path(alternativeMusicPath);

    char** acms;
    int acmsLength = fileNameListInit(alternativeMusicPath, &acms, 0, 0);
    if (acmsLength != -1) {
        if (acmsLength > 0) {
            configSetString(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MUSIC_PATH1_KEY, "data\\sound\\music\\");
            configSetString(&gGameConfig, GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MUSIC_PATH2_KEY, "data\\sound\\music\\");
        }
        fileNameListFree(&acms, 0);
    }

    // SFALL: Custom config file name.
    char* customConfigFileName = nullptr;
    configGetString(&gSfallConfig, SFALL_CONFIG_MISC_KEY, SFALL_CONFIG_CONFIG_FILE, &customConfigFileName);

    const char* configFileName = customConfigFileName != nullptr && *customConfigFileName != '\0'
        ? customConfigFileName
        : DEFAULT_GAME_CONFIG_FILE_NAME;

    // Make `fallout2.cfg` file path.
    char* executable = argv[0];
    char* ch = strrchr(executable, '\\');
    if (ch != nullptr) {
        *ch = '\0';
        if (isMapper) {
            snprintf(gGameConfigFilePath,
                sizeof(gGameConfigFilePath),
                "%s\\%s",
                executable,
                MAPPER_CONFIG_FILE_NAME);
        } else {
            snprintf(gGameConfigFilePath,
                sizeof(gGameConfigFilePath),
                "%s\\%s",
                executable,
                configFileName);
        }
        *ch = '\\';
    } else {
        if (isMapper) {
            strcpy(gGameConfigFilePath, MAPPER_CONFIG_FILE_NAME);
        } else {
            strcpy(gGameConfigFilePath, configFileName);
        }
    }

    // Read contents of `fallout2.cfg` into config. The values from the file
    // will override the defaults above.
    configRead(&gGameConfig, gGameConfigFilePath, false);

    // Add key-values from command line, which overrides both defaults and
    // whatever was loaded from `fallout2.cfg`. For this run only (gameConfigWriteWithoutOverrides).
    gameConfigNoteOverrides(argc, argv);
    configParseCommandLineArguments(&gGameConfig, argc, argv);
    gameConfigReadOverrides();

    // CE: Normalize and resolve asset bundle paths.
    gameConfigResolvePath(GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_DAT_KEY);
    gameConfigResolvePath(GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY);
    gameConfigResolvePath(GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_CRITTER_DAT_KEY);
    gameConfigResolvePath(GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_CRITTER_PATCHES_KEY);
    gameConfigResolvePath(GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_CRITTER_PATCHES_KEY);
    gameConfigResolvePath(GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MUSIC_PATH1_KEY);
    gameConfigResolvePath(GAME_CONFIG_SOUND_KEY, GAME_CONFIG_MUSIC_PATH2_KEY);

    gGameConfigInitialized = true;

    return true;
}

// Saves game config into `fallout2.cfg`.
//
// 0x444C14
bool gameConfigSave()
{
    if (!gGameConfigInitialized) {
        return false;
    }

    if (!gameConfigWriteWithoutOverrides()) {
        return false;
    }

    return true;
}

// Frees game config, optionally saving it.
//
// 0x444C3C
bool gameConfigExit(bool shouldSave)
{
    if (!gGameConfigInitialized) {
        return false;
    }

    bool result = true;

    if (shouldSave) {
        if (!gameConfigWriteWithoutOverrides()) {
            result = false;
        }
    }

    configFree(&gGameConfig);

    gGameConfigInitialized = false;

    return result;
}

static void gameConfigResolvePath(const char* section, const char* key)
{
    char* path;
    configGetString(&gGameConfig, section, key, &path);
    compat_windows_path_to_native(path);
    compat_resolve_path(path);
}

} // namespace fallout
