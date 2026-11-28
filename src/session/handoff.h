// Wczytanie handoff.json przygotowanego przez probe_kit (clauncher).
// Plik sklada sie z kilku osobnych obiektow JSON, po jednym na linie.
#pragma once

#include <string>
#include <string_view>

#include "session/config.h"

namespace kobuz {

bool load_handoff(std::string_view path, SessionConfig& out, std::string& error);

}  // namespace kobuz
