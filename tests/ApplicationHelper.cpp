// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// A program that another one starts, and one for the console, see tests/application/CMakeLists.txt.

#undef NDEBUG

#include <cassert>

#ifdef _WIN32
# include <windows.h>
#endif

int main()
{
   #ifdef _WIN32
    const char* const image = reinterpret_cast<const char*>(GetModuleHandleW(nullptr));
    const LONG header = reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew;
    assert(reinterpret_cast<const IMAGE_NT_HEADERS*>(image + header)->OptionalHeader.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI);
   #endif
    return 7;
}
