// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Windows.h>

namespace vc::DxgiHook {

void Install(HMODULE hModule);
// DLL_PROCESS_DETACH only (loader lock held): non-blocking, releases nothing.
void ShutdownForProcessExit();

} // namespace vc::DxgiHook
