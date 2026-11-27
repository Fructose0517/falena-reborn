// Colour pass (DEVLOG "Vibrant colours"): an optional ReShade-style grade of the game picture in
// the window, after upscaling. "Vibrant" raises saturation most where colours are dull (vibrance),
// adds a little saturation and a gentle S-curve contrast; "Original" leaves the picture untouched.
//
// SUIKODEN_COLOURS=vibrant (PC Settings > Graphics > Colours, live). Tuning: SUIKODEN_VIBRANCE
// (default 0.35), SUIKODEN_SATURATION (0.05), SUIKODEN_CONTRAST (0.15).
//
// The same GLSL function runs in two places: at the end of FSR's RCAS pass
// (runtime/suikoden5_upscale.cpp) and in a plain bilinear shader that the other picture draws use
// (suikodenColourDraw: the bilinear fallback, frame generation and its static 2D overlay).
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
vec3 grade(vec3 c)
{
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
        const char *mode = std::getenv("SUIKODEN_COLOURS");
        g_colour.on = mode && std::strcmp(mode, "vibrant") == 0;
        g_colour.vibrance = envFloat("SUIKODEN_VIBRANCE", g_colour.vibrance);
        g_colour.saturation = envFloat("SUIKODEN_SATURATION", g_colour.saturation);
        g_colour.contrast = envFloat("SUIKODEN_CONTRAST", g_colour.contrast);
        std::string source = kDrawShader;
        source.replace(source.find("//GRADE"), 7, kGradeGlsl);
        g_colour.draw = LoadShaderFromMemory(nullptr, source.c_str());
        g_colour.ok = IsShaderValid(g_colour.draw);
        std::fprintf(stderr, "[COLOUR] %s (vibrance %.2f, saturation %.2f, contrast %.2f)%s\n", g_colour.on ? "vibrant" : "original",
                     g_colour.vibrance, g_colour.saturation, g_colour.contrast, g_colour.ok ? "" : "; shader failed, original colours");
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
}

// DrawTexturePro of the game picture, graded when colours are on.
void suikodenColourDraw(Texture2D tex, Rectangle src, Rectangle dst)
{
    const bool on = suikodenColourOn();
    if (on)
    {
        BeginShaderMode(g_colour.draw);
        suikodenColourUniforms(g_colour.draw);
    }
    DrawTexturePro(tex, src, dst, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
    if (on)
        EndShaderMode();
}
