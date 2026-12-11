// Text-to-speech for unvoiced dialogue (DEVLOG "Text-to-speech"; ROADMAP "Quality of life and
// accessibility", item 13). PC Settings > Sound > Read dialogue aloud (SUIKODEN_SPEECH: 1 = in
// unvoiced scenes, all = every unvoiced line) and Speech speed (SUIKODEN_SPEECH_RATE).
//
// Lines come from the dialogue log's capture (runtime/suikoden5_text.cpp -> suikodenDialogueLogAdd,
// runtime/suikoden5_dialogue_log.cpp), already expanded by the game and in its Latin-1. A line the
// game voices is not read. The event script says which ones: the command FF B5 right before a
// show-message (opcode 0x71) plays the next voice clip (suikodenSpeechNextLine), and a scene's
// script without any FF B5 is not voice-acted (suikodenSpeechSceneVoiced, read when the scene's
// script is set). Where the script was not seen (text shown another way, a scene entered by a
// save state), the voice clips the disc reads decide (tools/cmake/disc-voices.h,
// discVoicesNoteClip): the line waits kSettleMs and counts as voiced when an AHX clip started
// between kBeforeMs before it and then. A new line stops the one being read.
// Suikoden V voices only part of its cutscenes: in the default mode (1) no line is read in a
// voice-acted scene, so the reading never alternates with the game's actors (user report:
// Sialeeds' unvoiced lines between voiced ones). "all" reads every unvoiced line.
//
// Speech uses Windows' own voices (SAPI) on its own thread: the game never waits for it. The voice
// is the first installed one in the game's language (languageVoice; the European disc's five
// languages, English on the US disc), chosen again when the language changes (it is picked at the
// European disc's boot). Without a voice for that language the English one reads, and a message
// says once how to add one (DEVLOG "Text-to-speech in the game's language"); Windows' default
// voice when there is no English one either. SUIKODEN_SPEECH_LOG=1 prints each decision ([SPEECH]).
#include "suikoden5_switch.h"
#include "suikoden5_i18n.h" // suikodenLanguage, suikodenTr
#include "../tools/cmake/disc-voices.h" // voice clip counter

void suikodenShowToast(const std::string &text); // runtime/suikoden5_savestate.cpp

bool suikodenMpegPlaying(); // runtime/suikoden5_movie_hd.cpp: a movie picture in the last 0.5 s

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sapi.h>
#pragma comment(lib, "sapi.lib")
#pragma comment(lib, "ole32.lib")
#endif

namespace
{
    // Palace audience and Lordlake flashback (DEVLOG "Text-to-speech", speech-pre-lordlake-2158/
    // -2160): every voiced line's clip was read 37-50 ms after the line. A clip read just before the
    // line still counts (kBeforeMs), but not the previous line's when the player advances quickly.
    constexpr int64_t kSettleMs = 400;
    constexpr int64_t kBeforeMs = 300;

    struct Line
    {
        std::wstring say;
        std::string shown; // for the log
        int64_t at = 0;    // when the game showed it
        int script = -1;   // the script's FF B5: 1 voiced, 0 not, -1 unknown
        uint64_t clips = 0;
        uint64_t id = 0;
    };

    std::mutex g_mutex;
    std::condition_variable g_wake;
    Line g_line;
    uint64_t g_lineId = 0;
    bool g_started = false;
    std::atomic<int> g_enabled{-1}; // -1: not read yet, 0 off, 1 unvoiced scenes, 2 every unvoiced line
    std::atomic<uint64_t> g_sceneClips{0}; // clip count when the current scene's event file was loaded
    std::atomic<int> g_sceneVoiced{-1};    // the scene's script: 1 voice-acted, 0 not, -1 unknown
    int g_nextLine = -1;                   // EE thread: the show-message command's FF B5
    std::atomic<int> g_rate{0};     // SAPI -10..10
    std::string g_lastSpeaker;      // EE thread only

    int64_t nowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    bool logging()
    {
        static const bool log = suikodenSwitchSet(suikoden_switch::SPEECH_LOG);
        return log;
    }

    int rateOf(const char *value)
    {
        if (std::strcmp(value, "slow") == 0)
            return -3;
        if (std::strcmp(value, "fast") == 0)
            return 3;
        if (std::strcmp(value, "faster") == 0)
            return 6;
        return 0;
    }

    void readSettings()
    {
        if (g_enabled.load() >= 0)
            return;
        g_rate = rateOf(suikodenSwitch(suikoden_switch::SPEECH_RATE));
        g_enabled = suikodenSwitchIs(suikoden_switch::SPEECH, "1") ? 1 : suikodenSwitchIs(suikoden_switch::SPEECH, "all") ? 2 : 0;
    }

    // The game's text: #Name# and [Place] are highlight markers, '\n' its own line breaks.
    std::wstring speakable(const std::string &latin1)
    {
        std::wstring out;
        for (unsigned char c : latin1)
        {
            if (c == '#' || c == '[' || c == ']')
                continue;
            if (c == '\n' || c == '\t' || c == '\r')
                c = ' ';
            if (c == ' ' && (out.empty() || out.back() == L' '))
                continue;
            out.push_back(wchar_t(c)); // Latin-1 is the first 256 code points
        }
        while (!out.empty() && out.back() == L' ')
            out.pop_back();
        return out;
    }

#ifdef _WIN32
    // A voice of another language reads the text with its own pronunciation (a French Windows'
    // default voice gave English a heavy accent; user report), so the voice follows the game's
    // language: the first voice of it, main region first, from the SAPI voices and then Windows'
    // newer OneCore voices (most SAPI programs can use those tokens too). Language ids (LCID, hex).
    ISpObjectToken *languageVoice(int language)
    {
        static const wchar_t *const kEnglish[] = {L"Language=409", L"Language=809", L"Language=c09", L"Language=1009",
                                                  L"Language=4009", L"Language=1409", L"Language=1809", L"Language=1c09", nullptr};
        static const wchar_t *const kFrench[] = {L"Language=40c", L"Language=c0c", L"Language=80c", L"Language=100c", nullptr};
        static const wchar_t *const kItalian[] = {L"Language=410", L"Language=810", nullptr};
        static const wchar_t *const kGerman[] = {L"Language=407", L"Language=c07", L"Language=807", nullptr};
        static const wchar_t *const kSpanish[] = {L"Language=c0a", L"Language=40a", L"Language=80a", L"Language=540a", nullptr};
        static const wchar_t *const *const kByLanguage[] = {kEnglish, kFrench, kItalian, kGerman, kSpanish};
        const wchar_t *const *languages = kByLanguage[language >= 0 && language <= 4 ? language : 0];
        static const wchar_t *const kCategories[] = {
            SPCAT_VOICES, L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices"};
        for (const wchar_t *category : kCategories)
        {
            ISpObjectTokenCategory *voices = nullptr;
            if (FAILED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL, IID_ISpObjectTokenCategory,
                                        reinterpret_cast<void **>(&voices))) || !voices)
                continue;
            ISpObjectToken *found = nullptr;
            if (SUCCEEDED(voices->SetId(category, FALSE)))
                for (const wchar_t *const *language = languages; *language; ++language)
                {
                    IEnumSpObjectTokens *list = nullptr;
                    if (SUCCEEDED(voices->EnumTokens(*language, nullptr, &list)) && list)
                    {
                        list->Next(1, &found, nullptr);
                        list->Release();
                    }
                    if (found)
                        break;
                }
            voices->Release();
            if (found)
                return found;
        }
        return nullptr;
    }

    std::string tokenName(ISpObjectToken *token)
    {
        std::string name;
        wchar_t *text = nullptr;
        if (token && SUCCEEDED(token->GetStringValue(nullptr, &text)) && text)
        {
            for (const wchar_t *c = text; *c; ++c)
                name.push_back(*c < 0x80 ? char(*c) : '?');
            CoTaskMemFree(text);
        }
        return name;
    }

    void worker()
    {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
            return;
        ISpVoice *voice = nullptr;
        if (FAILED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, reinterpret_cast<void **>(&voice))) || !voice)
        {
            std::fprintf(stderr, "[SPEECH] no Windows speech voice: text-to-speech off\n");
            g_enabled = 0;
            return;
        }
        // The voice for the game's language, chosen before the first line read and again when the
        // language changes; a language without a voice is told once (missing).
        int voiceLanguage = -1;
        bool missing[5] = {};
        const auto chooseVoice = [&](int language) {
            static const char *const kNames[] = {"English", "French", "Italian", "German", "Spanish"};
            voiceLanguage = language;
            ISpObjectToken *token = languageVoice(language);
            if (!token && language != 0)
            {
                std::fprintf(stderr, "[SPEECH] no %s voice installed: the English voice reads the text\n", kNames[language]);
                if (!missing[language])
                {
                    missing[language] = true;
                    suikodenShowToast(suikodenTr("Add a voice for this language in Windows' Speech settings."));
                }
                token = languageVoice(0);
            }
            if (token)
            {
                const HRESULT hr = voice->SetVoice(token);
                std::fprintf(stderr, "[SPEECH] voice for %s: %s%s\n", kNames[language], tokenName(token).c_str(),
                             FAILED(hr) ? " (could not be used: Windows' default voice)" : "");
                token->Release();
            }
            else
                std::fprintf(stderr, "[SPEECH] no English voice installed: Windows' default voice reads the text "
                                     "(add one in Settings > Time & language > Speech)\n");
        };
        uint64_t done = 0;
        int rate = 0;
        bool inMovie = false;
        voice->SetRate(rate);
        std::unique_lock<std::mutex> lock(g_mutex);
        for (;;)
        {
            // Waits for the next line; meanwhile a movie that starts stops the line being read. A
            // movie's own soundtrack carries the voices of the lines shown over it (the boat scene's
            // dialogue is voiced in its movie background, user report 2026-11-30), so a line shown
            // just before its movie starts (the boat's first line, ~0.2 s) is not read either.
            while (g_line.id == done)
            {
                g_wake.wait_for(lock, std::chrono::milliseconds(100));
                const bool movie = suikodenMpegPlaying();
                if (movie && !inMovie)
                {
                    voice->Speak(L"", SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
                    if (logging())
                        std::fprintf(stderr, "[SPEECH] a movie started %lld ms after the line: reading stopped\n",
                                     (long long)(nowMs() - g_line.at));
                }
                inMovie = movie;
            }
            // A new line: stop the one being read at once.
            voice->Speak(L"", SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
            // Wait until the game has had time to start the line's voice clip (a newer line restarts
            // the wait).
            // (the script already said whether the line is voiced: no need to wait for its clip)
            const uint64_t id = g_line.id;
            const int64_t settle = g_line.script >= 0 ? 0 : kSettleMs;
            while (g_line.id == id && nowMs() < g_line.at + settle)
                g_wake.wait_for(lock, std::chrono::milliseconds(g_line.at + settle - nowMs()));
            if (g_line.id != id)
                continue;
            done = id;
            const Line line = g_line;
            lock.unlock();
            const uint64_t clips = suikoden::discVoiceClipCount().load();
            const int64_t clipAt = suikoden::discVoiceClipMs().load();
            // A line shown over a movie is voiced by the movie's soundtrack (see above).
            const bool overMovie = suikodenMpegPlaying();
            const bool voiced = overMovie || (line.script >= 0 ? line.script == 1
                                                               : clips != line.clips || (clips != 0u && clipAt >= line.at - kBeforeMs));
            const int scene = g_sceneVoiced.load();
            const bool voicedScene = !voiced && (scene == 1 || (scene < 0 && clips != g_sceneClips.load()));
            const int mode = g_enabled.load();
            const bool read = !voiced && mode != 0 && (mode == 2 || !voicedScene);
            if (logging())
                std::fprintf(stderr, "[SPEECH] %s (%s; last clip %lld ms from the line): \"%s\"\n",
                             overMovie ? "over a movie (its soundtrack is voiced), not read" : voiced ? "voiced, not read" : voicedScene && mode != 2 ? "unvoiced in a voiced scene, not read" : "read",
                             line.script >= 0 ? (scene >= 0 ? "script" : "script line, scene from clips") : scene >= 0 ? "script scene, line from clips" : "clips",
                             clips ? (long long)(clipAt - line.at) : 0LL, line.shown.c_str());
            if (read)
            {
                if (const int language = suikodenLanguage(); language != voiceLanguage)
                    chooseVoice(language);
                if (g_rate.load() != rate)
                    voice->SetRate(rate = g_rate.load());
                const HRESULT hr = voice->Speak(line.say.c_str(), SPF_ASYNC | SPF_PURGEBEFORESPEAK | SPF_IS_NOT_XML, nullptr);
                if (FAILED(hr))
                    std::fprintf(stderr, "[SPEECH] Speak failed (0x%08lX)\n", static_cast<unsigned long>(hr));
            }
            lock.lock();
        }
    }
#endif
}

// EE thread (runtime/suikoden5_dialogue_log.cpp): a dialogue line the game shows, Latin-1, with its
// speaker (empty when unknown).
void suikodenSpeechLine(const std::string &speaker, const std::string &text)
{
    readSettings();
    if (g_enabled.load() == 0 && !logging())
        return;
    std::wstring say = speakable(text);
    if (say.empty())
        return;
    // The speaker's name is read when it changes.
    if (!speaker.empty() && speaker != g_lastSpeaker)
        say = speakable(speaker) + L". " + say;
    g_lastSpeaker = speaker;
    std::lock_guard<std::mutex> lock(g_mutex);
#ifdef _WIN32
    if (!g_started)
    {
        g_started = true;
        std::thread(worker).detach();
    }
#endif
    g_line.say = std::move(say);
    g_line.shown = text;
    for (char &c : g_line.shown)
        if (c == '\n')
            c = ' ';
    g_line.at = nowMs();
    g_line.clips = suikoden::discVoiceClipCount().load();
    g_line.script = g_nextLine;
    g_nextLine = -1;
    g_line.id = ++g_lineId;
    if (logging())
        std::fprintf(stderr, "[SPEECH] %lld ms: line \"%s\"\n", (long long)g_line.at, g_line.shown.c_str());
    g_wake.notify_all();
}

// EE thread (runtime/suikoden5_text.cpp). The first line of another event file: a new scene,
// voice-acted or not as its script said (-1: its script was not seen).
void suikodenSpeechScene(int voiced)
{
    g_sceneClips = suikoden::discVoiceClipCount().load();
    g_sceneVoiced = voiced;
}
// A scene's script was set (also when the same event file is entered again).
void suikodenSpeechSceneVoiced(int voiced)
{
    g_sceneVoiced = voiced;
}
// The show-message command about to show a line: 1 the script voices it, 0 not, -1 unknown.
void suikodenSpeechNextLine(int voiced)
{
    g_nextLine = voiced;
}

// PC Settings (runtime/suikoden5_menu.cpp, window thread).
// mode: 0 off, 1 unvoiced scenes, 2 every unvoiced line (the setting's choices in order).
void suikodenSpeechSet(int mode)
{
    readSettings();
    g_enabled = mode;
    if (mode == 0)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_started)
        {
            // Stop the line being read: an empty line that is never spoken.
            g_line.say.clear();
            g_line.at = nowMs();
            g_line.id = ++g_lineId;
            g_wake.notify_all();
        }
    }
}

void suikodenSpeechSetRate(const char *value)
{
    readSettings();
    g_rate = rateOf(value ? value : "");
}
