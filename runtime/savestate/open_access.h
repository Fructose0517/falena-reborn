// Included first by the save-state translation units only (runtime/suikoden5_savestate.cpp
// and the build copies that carry a runtime/savestate/*.inc appendix): the serializer
// reads private members of runtime and IOP classes. The standard library is included
// before the keyword macros so that its own headers are processed unchanged; MSVC lays
// out members in declaration order regardless of access, so every class keeps the
// layout the rest of the program sees.
#pragma once
#define _ALLOW_KEYWORD_MACROS
#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <bitset>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#ifdef _WIN32
#include <intrin.h>
#endif
#include <immintrin.h>
#include <smmintrin.h>
#define private public
#define protected public
