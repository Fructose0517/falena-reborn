// Persistent settings (DEVLOG "Settings file"): %LOCALAPPDATA%\Falena-Reborn\settings.ini holds
// NAME=value lines (the same names as the environment variables, e.g. SUIKODEN_FPS60=1,
// SUIKODEN_FRAMEGEN=geometry); '#' or ';' starts a comment. Each one is applied to the process
// environment at startup unless that variable is already set, so a value given on the command
// line (or by tools/probe.sh) still wins. SUIKODEN_SETTINGS=FILE reads another file,
// SUIKODEN_SETTINGS=0 none.
//
// Applied in the library initialisation segment, before the ordinary static initialisers of
// the other files, some of which read their variables at startup.
#include "suikoden5_switch.h"
#include "suikoden5_paths.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

#ifdef _MSC_VER
#pragma warning(disable : 4073) // initializers put in library initialization area (intended)
#pragma init_seg(lib)
#endif

namespace
{
    std::string trim(const std::string &s)
    {
        size_t a = 0, b = s.size();
        while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
            ++a;
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
            --b;
        return s.substr(a, b - a);
    }

    void setVariable(const std::string &name, const std::string &value)
    {
#ifdef _WIN32
        _putenv_s(name.c_str(), value.c_str());
#else
        setenv(name.c_str(), value.c_str(), 0);
#endif
    }

    // A renamed switch's current name (DEVLOG "Switch registry, stage C": "aliases" in
    // runtime/switches.json), or the name itself.
    std::string currentName(const std::string &name)
    {
        for (const suikoden_switch::Alias *a = suikoden_switch::kAliases; a->oldName; ++a)
            if (name == a->oldName)
                return a->name;
        return name;
    }

    struct Settings
    {
        Settings()
        {
            // Variables set under an old name count as the new one unless that is set too.
            for (const suikoden_switch::Alias *a = suikoden_switch::kAliases; a->oldName; ++a)
                if (const char *old = std::getenv(a->oldName); old && old[0] && !std::getenv(a->name))
                    setVariable(a->name, old);
            std::string path;
            if (const char *v = suikodenSwitch(suikoden_switch::SETTINGS); v && v[0])
            {
                if (std::strcmp(v, "0") == 0)
                    return;
                path = v;
            }
            else if (const auto dir = suikodenDataDir(); !dir.empty())
                path = (dir / "settings.ini").string();
            if (path.empty())
                return;
            std::ifstream in(path);
            if (!in)
                return;
            int applied = 0, kept = 0;
            std::string line;
            while (std::getline(in, line))
            {
                const size_t comment = line.find_first_of("#;");
                if (comment != std::string::npos)
                    line.resize(comment);
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                std::string name = trim(line.substr(0, eq));
                const std::string value = trim(line.substr(eq + 1));
                if (name.empty())
                    continue;
                name = currentName(name); // a renamed switch's old name (runtime/switches.json "aliases")
                if (const char *existing = std::getenv(name.c_str()); existing && existing[0])
                {
                    ++kept; // given on the command line or by the launcher
                    continue;
                }
                setVariable(name, value);
                ++applied;
            }
            std::fprintf(stderr, "[SETTINGS] %d setting(s) from %s (%d already set)\n", applied, path.c_str(), kept);
        }
    };
    Settings g_settings;
}
