// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Wrapper around vendored MIT-licensed VISE SDK headers (Copyright (c) 2026 letilav0).
// Suppresses MSVC /W4 struct-padding warning C4324 on alignas(16) types such as AlignedVec3.

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324)
#endif

#include <vise.h>
#include <vise.hpp>
#include <vise_natives.hpp>
#include <vise_game.hpp>

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif
