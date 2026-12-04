// Controller mappings (DEVLOG "Linux: controllers without a mapping"). raylib reads a controller's
// buttons through GLFW's gamepad API, which needs an SDL_GameControllerDB mapping for the
// controller's GUID. Without one the controller is still "available" (raylib only checks that the
// joystick is present), so the game saw it, showed its name and read every button as released.
// Windows hides this for most pads (XInput needs no mapping); on Linux a USB HID pad such as the
// GameSir G7 Pro (GUID 03000000373500002210000010010000) has no Linux line in GLFW's built-in list
// or in the community database.
//
// Mappings are added after the window opens (GLFW is initialised then), later ones replacing
// earlier ones for the same GUID:
//   1. the built-in lines below (controllers checked on real hardware);
//   2. <data folder>/gamecontrollerdb.txt, for example SDL_GameControllerDB's file or a line made
//      with a mapping tool;
//   3. SDL_GAMECONTROLLERCONFIG, which Steam sets for the controllers it knows (Steam Input,
//      Steam Deck).
// GLFW skips lines for other platforms.
//
// Linux only for now: on Windows these mappings (and Steam's SDL_GAMECONTROLLERCONFIG) would change
// how controllers that work today are read, which has not been tested there. The file builds to
// nothing on Windows and the window code does not call it.
#ifndef _WIN32
#include "suikoden5_paths.h"
#include "raylib.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

namespace
{
    // GameSir G7 Pro, USB, Linux (hid-generic): the layout of its Mac OS X line in
    // SDL_GameControllerDB, checked button by button with the controller (raw buttons 0-14 and
    // hat 0, sticks on axes 0-3, triggers on axes 5 and 4 resting at -1).
    constexpr const char *kBuiltin =
        "03000000373500002210000010010000,GameSir G7 Pro,a:b0,b:b1,back:b10,dpdown:h0.4,dpleft:h0.8,"
        "dpright:h0.2,dpup:h0.1,guide:b12,leftshoulder:b6,leftstick:b13,lefttrigger:a5,leftx:a0,"
        "lefty:a1,rightshoulder:b7,rightstick:b14,righttrigger:a4,rightx:a2,righty:a3,start:b11,"
        "x:b3,y:b4,platform:Linux,\n";

    int lines(const std::string &text)
    {
        int n = 0;
        for (size_t at = 0; at < text.size();)
        {
            const size_t end = text.find('\n', at);
            const std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
            if (!line.empty() && line[0] != '#' && line.find(',') != std::string::npos)
                ++n;
            if (end == std::string::npos)
                break;
            at = end + 1;
        }
        return n;
    }

    void add(const std::string &text, const char *from)
    {
        if (text.empty())
            return;
        const int result = SetGamepadMappings(text.c_str());
        std::fprintf(stderr, "[PAD] %d controller mapping line(s) from %s%s\n", lines(text), from,
                     result ? "" : " (GLFW reported an error in at least one line)");
    }
}

void suikodenLoadGamepadMappings()
{
    add(kBuiltin, "the built-in list");
    const auto data = suikodenDataDir();
    if (!data.empty())
    {
        std::ifstream file(data / "gamecontrollerdb.txt");
        if (file)
        {
            std::ostringstream text;
            text << file.rdbuf();
            add(text.str(), "gamecontrollerdb.txt in the data folder");
        }
    }
    if (const char *env = std::getenv("SDL_GAMECONTROLLERCONFIG"); env && *env)
    {
        std::string text = env;
        if (text.back() != '\n')
            text += '\n';
        add(text, "SDL_GAMECONTROLLERCONFIG");
    }
}

#endif // _WIN32
