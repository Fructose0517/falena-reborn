// Quick resume, window side (DEVLOG "Quick resume"; state handling in runtime/suikoden5_savestate.cpp).
// While the boot waits at its first clean point, the window shows "Resume / Title screen":
// Up/Down choose, Enter or Cross confirms, Esc or Circle picks the title screen. The game sees no
// input until every button is released afterwards (suikodenMenuHoldInput).
//
// Quit dialog (DEVLOG "Quit dialog"): closing the window (its X button, Alt+F4 or Esc) first asks
// "Quit the game?": that unsaved progress is lost, or, with the experimental quick resume
// (SUIKODEN_RESUME=1), the age of the last auto-save and whether quitting writes a new one;
// the game is paused meanwhile (g_suikodenPauseGame). Quit / Keep playing; Esc or Circle keeps
// playing, a second close request quits. Not a player option; SUIKODEN_QUIT_CONFIRM=0 skips it in
// development builds only (a debug switch; tools/probe.sh sets it). SUIKODEN_QUIT_AUTO=keep|quit answers after
// 1.5 s and writes quit-dialog.png into SUIKODEN_VRAM_DUMP_DIR (probes).
//
// Return to title dialog (DEVLOG "Return to title: a dialog, straight to the title screen"): the
// PC Settings page's "Return to title" asks the same way, "Return to the title screen?", Return
// to title / Keep playing, the game paused meanwhile; then the window shows black until the title
// starts. SUIKODEN_TITLE_AUTO=keep|title answers after 1.5 s and writes title-dialog.png, and the
// window 1 s into the black as title-cover.png (probes).
//
// Pause in background (PC Settings > Gameplay, on by default; DEVLOG "Pause in background"): once
// the window has had the focus, losing it (another window, minimised) holds the game, sound
// included, and dims the picture under "Paused" until the window is active again. A window that
// never had the focus (probes open on the second screen without it) is not paused; tools/probe.sh
// also sets SUIKODEN_PAUSE_IN_BACKGROUND=0. The Pause key pauses and resumes by hand the same way.
#include "suikoden5_switch.h"
#include "raylib.h"
#include "rlgl.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "suikoden5_i18n.h"

bool suikodenResumePromptOpen();      // runtime/suikoden5_savestate.cpp
std::string suikodenResumeSavedAt();
void suikodenResumeAnswer(bool resume);
void suikodenMenuHoldInput();         // runtime/suikoden5_menu.cpp
int suikodenResumeQuitPlan();         // runtime/suikoden5_savestate.cpp: 0 saves, 1 off, 2 too short
long long suikodenResumeAgeSeconds(); // -1: no auto-save
bool suikodenResumeQuitReady();
bool suikodenCloseRequested();        // script step close
extern std::atomic<bool> g_suikodenPauseGame;
extern std::atomic<bool> g_suikodenPauseBackground; // runtime/suikoden5_savestate.cpp
extern std::atomic<bool> g_suikodenCloseAsk; // script step closeask: one close request, like the X button
bool suikodenUiBegin(int width, int height); // runtime/suikoden5_game_ui.cpp
void suikodenUiEnd();
void suikodenUiWindow(float x, float y, float w, float h);
void suikodenUiBar(float x, float y, float w, float h);
float suikodenUiTextWidth(const std::string &latin1);
void suikodenUiText(float x, float y, const std::string &latin1, Color tint);
bool suikodenDialogueLogOpen();       // runtime/suikoden5_dialogue_log.cpp
void suikodenDialogueLogClose();
void suikodenDialogueLogFrame(int width, int height);
extern std::atomic<bool> g_suikodenTitleAsk; // runtime/suikoden5_options_page.cpp: open the dialog
void suikodenTitleAnswer(bool returnToTitle);
bool suikodenTitleCover();

namespace
{
    bool padPressed(int button)
    {
        return IsGamepadAvailable(0) && IsGamepadButtonPressed(0, button);
    }

    // Quit flow: 0 playing, 1 asking, 2 saving / closing.
    int g_quitStage = 0;
    int g_quitChoice = 0; // 0 quit, 1 keep playing
    std::chrono::steady_clock::time_point g_quitOpened;
    // Return to title dialog: 0 closed, 1 asking.
    int g_titleStage = 0;
    int g_titleChoice = 0; // 0 return to title, 1 keep playing
    std::chrono::steady_clock::time_point g_titleOpened;
    // Always on for players (user decision 2026-11-28); SUIKODEN_QUIT_CONFIRM=0 is a debug switch,
    // so it counts only in development builds.
    std::atomic<bool> g_quitConfirm{!suikodenSwitchIs(suikoden_switch::QUIT_CONFIRM, "0")};

    std::string ageText(long long seconds)
    {
        if (seconds < 0)
            return suikodenTr("No auto-save yet");
        if (seconds < 90)
            return suikodenTr("Last auto-save: just now");
        if (seconds < 90 * 60)
            return suikodenTrf("Last auto-save: %lld minutes ago", (seconds + 30) / 60);
        if (seconds < 36 * 3600)
            return suikodenTrf("Last auto-save: %lld hours ago", (seconds + 1800) / 3600);
        return suikodenTrf("Last auto-save: %lld days ago", (seconds + 43200) / 86400);
    }

    // In the game's style (the name-entry windows' frame, font and selection bar; runtime/
    // suikoden5_game_ui.cpp), laid out in the game's 640x448 space.
    bool drawGamePanel(int width, int height, const std::string &title, const std::string lines[], int lineCount, const std::string choices[], int choice)
    {
        float textW = suikodenUiTextWidth(title);
        for (int i = 0; i < lineCount; ++i)
            textW = std::max(textW, suikodenUiTextWidth(lines[i]));
        float choiceW = 0;
        for (int i = 0; i < 2; ++i)
            choiceW = std::max(choiceW, suikodenUiTextWidth(choices[i]));
        const float barW = choiceW + 60.0f;
        const float w = std::min(620.0f, std::max(textW, barW) + 56.0f);
        const float h = 24.0f + 20.0f + 14.0f + float(lineCount) * 24.0f + 10.0f + 2.0f * 26.0f + 18.0f;
        const float x = (640.0f - w) / 2.0f, y = (448.0f - h) / 2.0f;
        if (!suikodenUiBegin(width, height))
            return false; // no art: the plain panel draws its own dim layer
        DrawRectangle(0, 0, width, height, Color{0, 0, 0, 110});
        suikodenUiWindow(x, y, w, h);
        float cy = y + 24.0f;
        suikodenUiText(x + (w - suikodenUiTextWidth(title)) / 2.0f, cy, title, WHITE);
        cy += 20.0f + 14.0f;
        for (int i = 0; i < lineCount; ++i)
        {
            suikodenUiText(x + (w - suikodenUiTextWidth(lines[i])) / 2.0f, cy, lines[i], Color{205, 205, 205, 255});
            cy += 24.0f;
        }
        cy += 10.0f;
        for (int i = 0; i < 2; ++i)
        {
            if (i == choice)
                suikodenUiBar(x + (w - barW) / 2.0f, cy - 2.0f, barW, 24.0f);
            suikodenUiText(x + (w - suikodenUiTextWidth(choices[i])) / 2.0f, cy, choices[i], WHITE);
            cy += 26.0f;
        }
        suikodenUiEnd();
        return true;
    }

    void drawPanel(int width, int height, const std::string &title, const std::string lines[], int lineCount, const std::string choices[], int choice)
    {
        {
            static const bool gameStyle = [] { const char *v = suikodenSwitch(suikoden_switch::GAME_UI); return !(v && v[0] == '0'); }();
            if (gameStyle)
            {
                // When the art is missing the plain panel follows.
                if (drawGamePanel(width, height, title, lines, lineCount, choices, choice))
                    return;
            }
        }
        const int font = std::max(16, height / 26);
        const int titleFont = font + font / 4;
        int textW = MeasureText(title.c_str(), titleFont);
        for (int i = 0; i < lineCount; ++i)
            textW = std::max(textW, MeasureText(lines[i].c_str(), font));
        const int panelW = std::min(width - 32, textW + font * 4);
        const int panelH = font * 4 + lineCount * font * 3 / 2 + font * 4 + font;
        const int x = (width - panelW) / 2, y = (height - panelH) / 2;
        DrawRectangle(0, 0, width, height, Color{0, 0, 0, 150});
        DrawRectangle(x, y, panelW, panelH, Color{20, 22, 30, 240});
        DrawRectangleLines(x, y, panelW, panelH, Color{200, 170, 90, 255});
        int cy = y + font;
        DrawText(title.c_str(), x + (panelW - MeasureText(title.c_str(), titleFont)) / 2, cy, titleFont, Color{240, 210, 130, 255});
        cy += font * 2;
        for (int i = 0; i < lineCount; ++i)
        {
            if (!lines[i].empty())
                DrawText(lines[i].c_str(), x + (panelW - MeasureText(lines[i].c_str(), font)) / 2, cy, font, Color{170, 175, 195, 255});
            cy += font * 3 / 2;
        }
        cy += font / 2;
        for (int i = 0; i < 2; ++i)
        {
            const bool selected = i == choice;
            const int w = MeasureText(choices[i].c_str(), font);
            if (selected)
                DrawRectangle(x + font, cy - font / 3, panelW - font * 2, font + font * 2 / 3, Color{70, 60, 30, 255});
            DrawText(choices[i].c_str(), x + (panelW - w) / 2, cy, font, selected ? Color{255, 240, 200, 255} : Color{200, 200, 200, 255});
            cy += font * 2;
        }
    }

    void drawQuitDialog(int width, int height)
    {
        const int plan = suikodenResumeQuitPlan();
        std::string lines[2];
        int lineCount = 2;
        if (plan == 1)
        {
            // Quick resume off (the default for v0.1.0): only the game's own saves count.
            lines[0] = suikodenTr("Progress since your last save will be lost.");
            lineCount = 1;
        }
        else
        {
            lines[0] = suikodenTr(plan == 0 ? "Your place will be auto-saved for next time." : "Played less than 5 minutes: no new auto-save.");
            lines[1] = ageText(suikodenResumeAgeSeconds());
        }
        const std::string choices[2] = {suikodenTr("Quit"), suikodenTr("Keep playing")};
        drawPanel(width, height, suikodenTr("Quit the game?"), lines, lineCount, choices, g_quitChoice);
        // Probe screenshot of the dialog (SUIKODEN_QUIT_AUTO).
        static bool shot = false;
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (!shot && suikodenSwitchSet(suikoden_switch::QUIT_AUTO) && dir && dir[0] &&
            std::chrono::steady_clock::now() - g_quitOpened > std::chrono::milliseconds(1000))
        {
            shot = true;
            rlDrawRenderBatchActive();
            Image image = LoadImageFromScreen();
            const std::string path = std::string(dir) + "/quit-dialog.png";
            ExportImage(image, path.c_str());
            UnloadImage(image);
        }
    }
}

namespace
{
    void drawTitleDialog(int width, int height)
    {
        const std::string lines[1] = {suikodenTr("Progress since your last save will be lost.")};
        const std::string choices[2] = {suikodenTr("Return to title"), suikodenTr("Keep playing")};
        drawPanel(width, height, suikodenTr("Return to the title screen?"), lines, 1, choices, g_titleChoice);
        static bool shot = false; // probe screenshot (SUIKODEN_TITLE_AUTO)
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (!shot && suikodenSwitchSet(suikoden_switch::TITLE_AUTO) && dir && dir[0] &&
            std::chrono::steady_clock::now() - g_titleOpened > std::chrono::milliseconds(1000))
        {
            shot = true;
            rlDrawRenderBatchActive();
            Image image = LoadImageFromScreen();
            const std::string path = std::string(dir) + "/title-dialog.png";
            ExportImage(image, path.c_str());
            UnloadImage(image);
        }
    }

    // The Return to title dialog's input, window thread, every frame. A close request (the
    // window's X, Alt+F4) answers "Keep playing" and goes on to the quit dialog.
    void titleDialogInput(bool closeEvent)
    {
        if (g_titleStage == 0)
        {
            if (!g_suikodenTitleAsk.exchange(false, std::memory_order_acq_rel))
                return;
            g_titleStage = 1;
            g_titleChoice = 0;
            g_titleOpened = std::chrono::steady_clock::now();
            g_suikodenPauseGame.store(true, std::memory_order_release);
            SetExitKey(KEY_NULL); // Esc answers the dialog
            std::fprintf(stderr, "[TITLE] asking (controller: %s)\n", IsGamepadAvailable(0) ? GetGamepadName(0) : "none");
            return;
        }
        bool go = false, keep = closeEvent;
        const char *why = closeEvent ? "close request" : "";
        if (IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_RIGHT) ||
            padPressed(GAMEPAD_BUTTON_LEFT_FACE_UP) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN) ||
            padPressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT))
            g_titleChoice ^= 1;
        if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || padPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN))
        {
            (g_titleChoice == 0 ? go : keep) = true;
            why = padPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN) ? "controller Cross" : "Enter";
        }
        if (IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_BACKSPACE) || padPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT))
        {
            keep = true;
            why = padPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT) ? "controller Circle" : IsKeyPressed(KEY_ESCAPE) ? "Esc" : "Backspace";
        }
        if (const char *a = suikodenSwitch(suikoden_switch::TITLE_AUTO);
            a[0] && std::chrono::steady_clock::now() - g_titleOpened > std::chrono::milliseconds(1500))
        {
            (std::strcmp(a, "title") == 0 ? go : keep) = true;
            why = "SUIKODEN_TITLE_AUTO";
        }
        if (!go && !keep)
            return;
        if (go && keep)
            go = false;
        g_titleStage = 0;
        SetExitKey(KEY_ESCAPE);
        suikodenMenuHoldInput();
        suikodenTitleAnswer(go);
        g_suikodenPauseGame.store(false, std::memory_order_release);
        std::fprintf(stderr, "[TITLE] %s (%s, %.1f s after asking)\n", go ? "return to title" : "keep playing", why,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - g_titleOpened).count());
    }
}

bool &suikodenPauseInBackground()
{
    static bool on = [] { const char *v = suikodenSwitch(suikoden_switch::PAUSE_IN_BACKGROUND); return !(v && v[0] == '0'); }();
    return on;
}

namespace
{
    bool g_hadFocus = false;
    bool g_backgroundPaused = false;
    bool g_keyPaused = false;  // the Pause key
    bool g_pauseByKey = false; // the panel's hint: the Pause key, not the focus, holds the game
    std::chrono::steady_clock::time_point g_backgroundSince;

    // Window thread, every frame: holds the game while the window is in the background. Not while
    // the quit flow saves and closes (stage 2), which needs the game thread.
    // SUIKODEN_PAUSE_TEST=START,SECONDS (debug): the window counts as focused from the start and in
    // the background from START s after the first frame, for SECONDS s; pause.png goes to
    // SUIKODEN_VRAM_DUMP_DIR 1 s into it (a locked PC cannot move the focus for a test).
    bool testFocus(bool focused)
    {
        static double start = -1, length = 0;
        static const bool on = [] {
            const char *v = suikodenSwitch(suikoden_switch::PAUSE_TEST);
            return v[0] && std::sscanf(v, "%lf,%lf", &start, &length) == 2;
        }();
        if (!on)
            return focused;
        static const auto first = std::chrono::steady_clock::now();
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - first).count();
        return !(t >= start && t < start + length);
    }

    void backgroundPauseFrame()
    {
        const bool focused = testFocus(IsWindowFocused() && !IsWindowMinimized());
        if (focused)
            g_hadFocus = true;
        // The Pause key (Pause/Break) pauses and resumes by hand, whatever the setting.
        if (focused && IsKeyPressed(KEY_PAUSE) && g_quitStage == 0)
        {
            g_keyPaused = !g_keyPaused;
            std::fprintf(stderr, "[PAUSE] Pause key: %s\n", g_keyPaused ? "paused" : "resumed");
        }
        const bool background = suikodenPauseInBackground() && g_hadFocus && !focused;
        const bool pause = (background || g_keyPaused) && g_quitStage != 2;
        g_pauseByKey = g_keyPaused && !background;
        if (pause == g_backgroundPaused)
            return;
        g_backgroundPaused = pause;
        g_suikodenPauseBackground.store(pause, std::memory_order_release);
        if (pause)
        {
            g_backgroundSince = std::chrono::steady_clock::now();
            std::fprintf(stderr, "[PAUSE] window in the background: game paused\n");
        }
        else
        {
            suikodenMenuHoldInput(); // the click or key that brought the window back does not reach the game
            std::fprintf(stderr, "[PAUSE] window active again after %.1f s: game resumed\n",
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - g_backgroundSince).count());
        }
    }

    void drawBackgroundPause(int width, int height)
    {
        // The game's window art, as the dialogs (640x448 screen units); a plain panel without it.
        const std::string title = suikodenTr("Paused"),
                          line = suikodenTr(g_pauseByKey ? "Press Pause to go on." : "The game goes on when its window is active again.");
        const float w = std::min(620.0f, std::max(suikodenUiTextWidth(title), suikodenUiTextWidth(line)) + 56.0f);
        const float h = 24.0f + 20.0f + 14.0f + 24.0f + 14.0f;
        const float x = (640.0f - w) / 2.0f, y = (448.0f - h) / 2.0f;
        if (suikodenUiBegin(width, height))
        {
            DrawRectangle(0, 0, width, height, Color{0, 0, 0, 110});
            suikodenUiWindow(x, y, w, h);
            suikodenUiText(x + (w - suikodenUiTextWidth(title)) / 2.0f, y + 24.0f, title, WHITE);
            suikodenUiText(x + (w - suikodenUiTextWidth(line)) / 2.0f, y + 58.0f, line, Color{205, 205, 205, 255});
            suikodenUiEnd();
        }
        else
        {
            const int font = std::max(16, height / 26), titleFont = font + font / 4;
            const int panelW = std::min(width - 32, MeasureText(line.c_str(), font) + font * 4), panelH = font * 6;
            const int px = (width - panelW) / 2, py = (height - panelH) / 2;
            DrawRectangle(0, 0, width, height, Color{0, 0, 0, 150});
            DrawRectangle(px, py, panelW, panelH, Color{20, 22, 30, 240});
            DrawRectangleLines(px, py, panelW, panelH, Color{200, 170, 90, 255});
            DrawText(title.c_str(), px + (panelW - MeasureText(title.c_str(), titleFont)) / 2, py + font, titleFont, Color{240, 210, 130, 255});
            DrawText(line.c_str(), px + (panelW - MeasureText(line.c_str(), font)) / 2, py + font * 3 + font / 2, font, Color{170, 175, 195, 255});
        }
        static bool shot = false; // probe screenshot (SUIKODEN_PAUSE_TEST)
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (!shot && suikodenSwitchSet(suikoden_switch::PAUSE_TEST) && dir[0] &&
            std::chrono::steady_clock::now() - g_backgroundSince > std::chrono::milliseconds(1000))
        {
            shot = true;
            rlDrawRenderBatchActive();
            Image image = LoadImageFromScreen();
            ExportImage(image, (std::string(dir) + "/pause.png").c_str());
            UnloadImage(image);
        }
    }
}

// Window thread, after EndDrawing, every frame. closeEvent: raylib's close request of this frame
// (true for one frame only). Returns true when the window loop must end.
bool suikodenQuitFrame(bool closeEvent)
{
    backgroundPauseFrame();
    if (g_quitStage == 0)
        titleDialogInput(closeEvent);
    const bool scriptClose = suikodenCloseRequested(); // sticky: no dialog for scripts
    closeEvent = closeEvent || g_suikodenCloseAsk.exchange(false);
    if (g_quitStage == 0)
    {
        if (!closeEvent && !scriptClose)
            return false;
        if (suikodenDialogueLogOpen())
            suikodenDialogueLogClose(); // it pauses the game too: the dialogue asks next
        if (g_quitConfirm.load() && !scriptClose && !g_suikodenPauseGame.load())
        {
            g_quitStage = 1;
            g_quitChoice = 0;
            g_quitOpened = std::chrono::steady_clock::now();
            g_suikodenPauseGame.store(true, std::memory_order_release);
            SetExitKey(KEY_NULL); // Esc answers the dialog
            std::fprintf(stderr, "[QUIT] asking (controller: %s)\n", IsGamepadAvailable(0) ? GetGamepadName(0) : "none");
            return false;
        }
        g_quitStage = 2;
    }
    if (g_quitStage == 1)
    {
        bool quit = closeEvent || scriptClose; // a second close request quits
        bool keep = false;
        const char *why = closeEvent ? "second close request" : scriptClose ? "script" : "";
        if (IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_RIGHT) ||
            padPressed(GAMEPAD_BUTTON_LEFT_FACE_UP) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN) ||
            padPressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT))
        {
            g_quitChoice ^= 1;
            std::fprintf(stderr, "[QUIT] choice %s (%s)\n", g_quitChoice ? "keep playing" : "quit",
                         IsGamepadAvailable(0) && !IsKeyPressed(KEY_UP) && !IsKeyPressed(KEY_DOWN) && !IsKeyPressed(KEY_LEFT) && !IsKeyPressed(KEY_RIGHT)
                             ? "controller D-pad" : "arrow key");
        }
        if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || padPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN))
        {
            (g_quitChoice == 0 ? quit : keep) = true;
            why = padPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN) ? "controller Cross" : "Enter";
        }
        if (IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_BACKSPACE) || padPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT))
        {
            keep = true;
            why = padPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT) ? "controller Circle" : IsKeyPressed(KEY_ESCAPE) ? "Esc" : "Backspace";
        }
        if (const char *a = suikodenSwitch(suikoden_switch::QUIT_AUTO);
            a[0] && std::chrono::steady_clock::now() - g_quitOpened > std::chrono::milliseconds(1500))
        {
            (std::strcmp(a, "quit") == 0 ? quit : keep) = true;
            why = "SUIKODEN_QUIT_AUTO";
        }
        if (!quit && !keep)
            return false;
        SetExitKey(KEY_ESCAPE);
        suikodenMenuHoldInput();
        g_suikodenPauseGame.store(false, std::memory_order_release);
        std::fprintf(stderr, "[QUIT] %s (%s, %.1f s after asking)\n", quit ? "quit" : "keep playing", why,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - g_quitOpened).count());
        if (!quit)
        {
            g_quitStage = 0;
            return false;
        }
        g_quitStage = 2;
    }
    return suikodenResumeQuitReady();
}

// Window thread, every drawn frame, on top of everything else.
void suikodenResumeFrame(int width, int height)
{
    if (g_backgroundPaused)
        drawBackgroundPause(width, height); // under any dialog
    if (suikodenTitleCover())
    {
        // Return to title: black from the confirmation until the title starts (the menus closing
        // and the field fading out stay hidden).
        DrawRectangle(0, 0, width, height, BLACK);
        if (g_quitStage == 1)
            drawQuitDialog(width, height);
        // Probe screenshot of the window 1 s into the black (SUIKODEN_TITLE_AUTO).
        static bool shot = false;
        static auto since = std::chrono::steady_clock::now();
        static bool counting = false;
        if (!counting)
        {
            counting = true;
            since = std::chrono::steady_clock::now();
        }
        const char *dir = suikodenSwitch(suikoden_switch::VRAM_DUMP_DIR);
        if (!shot && suikodenSwitchSet(suikoden_switch::TITLE_AUTO) && dir && dir[0] &&
            std::chrono::steady_clock::now() - since > std::chrono::milliseconds(1000))
        {
            shot = true;
            rlDrawRenderBatchActive();
            Image image = LoadImageFromScreen();
            const std::string path = std::string(dir) + "/title-cover.png";
            ExportImage(image, path.c_str());
            UnloadImage(image);
        }
        return;
    }
    if (g_titleStage == 1)
    {
        drawTitleDialog(width, height);
        return;
    }
    if (g_quitStage == 0)
        suikodenDialogueLogFrame(width, height);
    if (g_quitStage == 1)
    {
        drawQuitDialog(width, height); // on top of the resume prompt, which waits meanwhile
        return;
    }
    static bool wasOpen = false;
    static int choice = 0; // 0 resume, 1 title screen
    const bool open = suikodenResumePromptOpen();
    if (!open)
    {
        if (wasOpen)
        {
            wasOpen = false;
            SetExitKey(KEY_ESCAPE);
        }
        return;
    }
    if (!wasOpen)
    {
        wasOpen = true;
        choice = 0;
        SetExitKey(KEY_NULL); // Esc answers "Title screen" instead of closing the game
        return;               // ignore keys already down when the prompt appears
    }
    if (IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_DOWN) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_UP) || padPressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN))
        choice ^= 1;
    bool answered = false;
    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || padPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN) || padPressed(GAMEPAD_BUTTON_MIDDLE_RIGHT))
        answered = true;
    if (IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_BACKSPACE) || padPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT))
    {
        choice = 1;
        answered = true;
    }
    if (answered)
    {
        suikodenMenuHoldInput();
        suikodenResumeAnswer(choice == 0);
    }

    const int font = std::max(16, height / 26);
    const int line = font * 2;
    const std::string when = suikodenResumeSavedAt();
    const std::string title = "Continue where you left off?";
    const std::string sub = when.empty() ? std::string() : "Saved " + when;
    const int panelW = std::min(width - 32, std::max(MeasureText(title.c_str(), font + font / 4), MeasureText(sub.c_str(), font)) + font * 4);
    const int panelH = font * 4 + line * 2 + font * 2;
    const int x = (width - panelW) / 2, y = (height - panelH) / 2;
    DrawRectangle(0, 0, width, height, Color{0, 0, 0, 150});
    DrawRectangle(x, y, panelW, panelH, Color{20, 22, 30, 240});
    DrawRectangleLines(x, y, panelW, panelH, Color{200, 170, 90, 255});
    int cy = y + font;
    DrawText(title.c_str(), x + (panelW - MeasureText(title.c_str(), font + font / 4)) / 2, cy, font + font / 4, Color{240, 210, 130, 255});
    cy += font * 2;
    if (!sub.empty())
        DrawText(sub.c_str(), x + (panelW - MeasureText(sub.c_str(), font)) / 2, cy, font, Color{170, 175, 195, 255});
    cy += font * 2;
    const char *labels[2] = {"Resume", "Title screen"};
    for (int i = 0; i < 2; ++i)
    {
        const bool selected = i == choice;
        const int w = MeasureText(labels[i], font);
        if (selected)
            DrawRectangle(x + font, cy - font / 3, panelW - font * 2, font + font * 2 / 3, Color{70, 60, 30, 255});
        DrawText(labels[i], x + (panelW - w) / 2, cy, font, selected ? Color{255, 240, 200, 255} : Color{200, 200, 200, 255});
        cy += line;
    }
}
