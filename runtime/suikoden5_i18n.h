#pragma once
// Our own on-screen text in the game's language (DEVLOG "Our text in five languages").
//
// The European disc asks for a language at boot and keeps it in one byte; the US disc is always
// English. suikodenTr() looks an English string up in runtime/i18n.tsv (built into
// runtime/suikoden5_i18n.inc by tools/i18n.py) and returns it in that language, in Latin-1 for the
// game's font; a string the table lacks comes back in English. Format strings ("%d", "%s") keep
// their placeholders in every language (tools/i18n.py checks).
#include <string>

// 0 English, 1 French, 2 Italian, 3 German, 4 Spanish (the game's own order).
int suikodenLanguage();
std::string suikodenTr(const std::string &english);
// snprintf with the translated format.
std::string suikodenTrf(const char *englishFormat, long long value);
