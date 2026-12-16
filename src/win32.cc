#include "win32.h"

#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "main.h"
#include "svga.h"
#include "window_manager.h"

#if __APPLE__ && TARGET_OS_IOS
#include "platform/ios/paths.h"
#endif

namespace fallout {

// 0x51E444
bool gProgramIsActive = false;

// The game plays by itself (rt/game/autotest.cc): a hidden window that never loses "focus", so it
// never sleeps on a focus loss. gnw_visible_override shows the window anyway (--autotest-visible).
bool gnw_headless = false;
bool gnw_visible_override = false;

#ifdef _WIN32
HANDLE GNW95_mutex = nullptr;
#endif

// A self-played run (--autotest) takes no part in the one-game-at-a-time rule: several run side by side, and his own
// game starts while they do. As in F1 (winmain.cc).
bool GNW95_beside = false;

int main(int argc, char* argv[])
{
    int rc;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--autotest") == 0) {
            GNW95_beside = true;
        }
    }

#if _WIN32
    if (!GNW95_beside) {
        GNW95_mutex = CreateMutexA(0, TRUE, "GNW95MUTEX");
        if (GetLastError() != ERROR_SUCCESS) {
            return 0;
        }
    }
#endif

#if __APPLE__ && TARGET_OS_IOS
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    chdir(iOSGetDocumentsPath());
#endif

#if __APPLE__ && TARGET_OS_OSX
    char* basePath = SDL_GetBasePath();
    chdir(basePath);
    SDL_free(basePath);
#endif

#if __ANDROID__
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    chdir(SDL_AndroidGetExternalStoragePath());
#endif

    if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        return EXIT_FAILURE;
    }

    atexit(SDL_Quit);

    SDL_ShowCursor(SDL_DISABLE);

    gProgramIsActive = true;
    rc = falloutMain(argc, argv);

#if _WIN32
    if (GNW95_mutex != nullptr) {
        CloseHandle(GNW95_mutex);
    }
#endif

    return rc;
}

} // namespace fallout

int main(int argc, char* argv[])
{
    return fallout::main(argc, argv);
}
