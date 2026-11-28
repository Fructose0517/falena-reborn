// Colour pass (DEVLOG "Vibrant colours"): an optional ReShade-style grade of the game picture in
// the window, after upscaling. "Vibrant" raises saturation most where colours are dull (vibrance),
// adds a little saturation and a gentle S-curve contrast; "Original" leaves the picture untouched.
//
// SUIKODEN_COLOURS=vibrant (PC Settings > Graphics > Colours, live). Tuning: SUIKODEN_VIBRANCE
// (default 0.35), SUIKODEN_SATURATION (0.05), SUIKODEN_CONTRAST (0.15).
//
// Colour-blind modes (DEVLOG "Colour-blind modes"): SUIKODEN_COLOUR_BLIND=protan|deutan|tritan
// (PC Settings > Graphics > Colour blindness, live), independent of the grade. Daltonisation: the
// picture is converted to linear light, the colour-vision deficiency is simulated with Machado,
// Oliveira and Fernandes' (2009) severity-1.0 matrices, and the part of the colour the viewer cannot
// see (original - simulated) is moved into the channels they can (Fidaner et al.). Colours a viewer
// with that deficiency can already tell apart change little; confusable pairs (red/green, or
// blue/yellow for tritan) are pushed apart. SUIKODEN_COLOUR_BLIND_STRENGTH (default 1.0) scales the
// shift; SUIKODEN_COLOUR_BLIND_SIMULATE=1 shows the simulation instead (for checking the modes).
//
// The same GLSL function runs in two places: at the end of FSR's RCAS pass
// (runtime/suikoden5_upscale.cpp) and in a plain bilinear shader that the other picture draws use
// (suikodenColourDraw: the bilinear fallback, frame generation and its static 2D overlay).
#include "suikoden5_switch.h"
#include "raylib.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace
{
    const char *kGradeGlsl = R"(
uniform float gradeVibrance;
uniform float gradeSaturation;
uniform float gradeContrast;
uniform float gradeCvd;         // 0 off, 1 protan, 2 deutan, 3 tritan
uniform float gradeCvdStrength; // > 0: correct; < 0: simulate
vec3 gradeDaltonise(vec3 c)
{
    // GLSL mat3 constructors are column-major: each line below is one column.
    mat3 sim;
    if (gradeCvd < 1.5)
        sim = mat3(0.152286, 0.114503, -0.003882, 1.052583, 0.786281, -0.048116, -0.204868, 0.099216, 1.051998);
    else if (gradeCvd < 2.5)
        sim = mat3(0.367322, 0.280085, -0.011820, 0.860646, 0.672501, 0.042940, -0.227968, 0.047413, 0.968881);
    else
        sim = mat3(1.255528, -0.078411, 0.004733, -0.076749, 0.930809, 0.691367, -0.178779, 0.147602, 0.303900);
    vec3 lin = pow(clamp(c, 0.0, 1.0), vec3(2.2));
    vec3 seen = clamp(sim * lin, 0.0, 1.0);
    if (gradeCvdStrength < 0.0)
        return pow(seen, vec3(1.0 / 2.2));
    vec3 e = lin - seen;
    // Red-green deficiencies: the lost red difference goes to green and blue; tritan: the lost
    // blue difference goes to red and green.
    vec3 shift = gradeCvd < 2.5 ? vec3(0.0, 0.7 * e.r + e.g, 0.7 * e.r + e.b) : vec3(e.r + 0.7 * e.b, e.g + 0.7 * e.b, 0.0);
    return pow(clamp(lin + gradeCvdStrength * shift, 0.0, 1.0), vec3(1.0 / 2.2));
}
vec3 grade(vec3 c)
{
    if (gradeCvd > 0.5)
        c = gradeDaltonise(c);
    if (gradeVibrance == 0.0 && gradeSaturation == 0.0 && gradeContrast == 0.0)
        return c;
    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float sat = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
    // Vibrance (as ReShade's Vibrance.fx): dull colours gain more than already saturated ones.
    c = mix(vec3(l), c, 1.0 + gradeSaturation + gradeVibrance * (1.0 - sat));
    c = clamp(c, 0.0, 1.0);
    // Contrast: blend toward a smoothstep S-curve (mid grey fixed, ends kept).
    c = mix(c, c * c * (3.0 - 2.0 * c), gradeContrast);
    return c;
}
)";

    const char *kDrawShader = R"(#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
out vec4 finalColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
//GRADE
void main()
{
    vec4 t = texture(texture0, fragTexCoord) * colDiffuse * fragColor;
    finalColor = vec4(grade(t.rgb), t.a);
}
)";

    struct Colour
    {
        bool tried = false;
        bool ok = false;
        bool on = false;
        float vibrance = 0.35f, saturation = 0.05f, contrast = 0.15f;
        int cvd = 0; // 0 off, 1 protan, 2 deutan, 3 tritan
        float cvdStrength = 1.0f;
        Shader draw{};
    };
    Colour g_colour;

    float envFloat(const char *name, float fallback)
    {
        const char *v = std::getenv(name);
        return v && v[0] ? static_cast<float>(std::atof(v)) : fallback;
    }

    void init()
    {
        g_colour.tried = true;
        const char *mode = suikodenSwitch(suikoden_switch::COLOURS);
        g_colour.on = mode && std::strcmp(mode, "vibrant") == 0;
        g_colour.vibrance = suikodenSwitchFloat(suikoden_switch::VIBRANCE, g_colour.vibrance);
        g_colour.saturation = suikodenSwitchFloat(suikoden_switch::SATURATION, g_colour.saturation);
        g_colour.contrast = suikodenSwitchFloat(suikoden_switch::CONTRAST, g_colour.contrast);
        if (const char *cb = suikodenSwitch(suikoden_switch::COLOUR_BLIND); cb && cb[0])
            g_colour.cvd = std::strcmp(cb, "protan") == 0 ? 1 : std::strcmp(cb, "deutan") == 0 ? 2 : std::strcmp(cb, "tritan") == 0 ? 3 : 0;
        g_colour.cvdStrength = suikodenSwitchFloat(suikoden_switch::COLOUR_BLIND_STRENGTH, g_colour.cvdStrength);
        if (const char *v = std::getenv("SUIKODEN_COLOUR_BLIND_SIMULATE"); v && v[0] == '1')
            g_colour.cvdStrength = -1.0f;
        std::string source = kDrawShader;
        source.replace(source.find("//GRADE"), 7, kGradeGlsl);
        g_colour.draw = LoadShaderFromMemory(nullptr, source.c_str());
        g_colour.ok = IsShaderValid(g_colour.draw);
        static const char *const kCvd[] = {"off", "protan", "deutan", "tritan"};
        std::fprintf(stderr, "[COLOUR] %s (vibrance %.2f, saturation %.2f, contrast %.2f), colour blindness %s%s%s\n",
                     g_colour.on ? "vibrant" : "original", g_colour.vibrance, g_colour.saturation, g_colour.contrast, kCvd[g_colour.cvd],
                     g_colour.cvdStrength < 0.0f ? " (simulated)" : "", g_colour.ok ? "" : "; shader failed, original colours");
    }
}

// GLSL text defining `vec3 grade(vec3)` and its uniforms, for other window shaders.
const char *suikodenColourGlsl()
{
    return kGradeGlsl;
}

bool suikodenColourOn()
{
    if (!g_colour.tried)
        init();
    return g_colour.on && g_colour.ok;
}

// Colour-blind mode: 0 off, 1 protan, 2 deutan, 3 tritan.
int suikodenColourBlind()
{
    if (!g_colour.tried)
        init();
    return g_colour.cvd;
}

void suikodenColourBlindSet(int mode)
{
    if (!g_colour.tried)
        init();
    g_colour.cvd = mode >= 0 && mode <= 3 ? mode : 0;
}

namespace
{
    // The draw shader is needed when either the grade or a colour-blind mode is on.
    bool passOn()
    {
        if (!g_colour.tried)
            init();
        return g_colour.ok && (g_colour.on || g_colour.cvd != 0);
    }
}

void suikodenColourSet(bool on)
{
    if (!g_colour.tried)
        init();
    g_colour.on = on;
}

// Sets the grade uniforms of a shader that includes suikodenColourGlsl() (zeros when off).
void suikodenColourUniforms(Shader shader)
{
    const bool on = suikodenColourOn();
    const float v = on ? g_colour.vibrance : 0.0f, s = on ? g_colour.saturation : 0.0f, c = on ? g_colour.contrast : 0.0f;
    SetShaderValue(shader, GetShaderLocation(shader, "gradeVibrance"), &v, SHADER_UNIFORM_FLOAT);
    SetShaderValue(shader, GetShaderLocation(shader, "gradeSaturation"), &s, SHADER_UNIFORM_FLOAT);
    SetShaderValue(shader, GetShaderLocation(shader, "gradeContrast"), &c, SHADER_UNIFORM_FLOAT);
    const float cvd = g_colour.ok ? float(g_colour.cvd) : 0.0f;
    SetShaderValue(shader, GetShaderLocation(shader, "gradeCvd"), &cvd, SHADER_UNIFORM_FLOAT);
    SetShaderValue(shader, GetShaderLocation(shader, "gradeCvdStrength"), &g_colour.cvdStrength, SHADER_UNIFORM_FLOAT);
}

// DrawTexturePro of the game picture, graded when colours or a colour-blind mode are on.
void suikodenColourDraw(Texture2D tex, Rectangle src, Rectangle dst)
{
    const bool on = passOn();
    if (on)
    {
        BeginShaderMode(g_colour.draw);
        suikodenColourUniforms(g_colour.draw);
    }
    DrawTexturePro(tex, src, dst, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
    if (on)
        EndShaderMode();
}
