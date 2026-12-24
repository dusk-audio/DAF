/*
 * Dusk Audio Framework (DAF)
 * Copyright (C) 2026 Dusk Audio
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with
 * or without fee is hereby granted, provided that the above copyright notice and this
 * permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
 * TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
 * NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#pragma once

#include "daf/DafUtils.hpp"

#include <clocale>
#include <cstring>

// Runs `check` (0 when it passes) with a decimal point, then with a comma and with the Arabic separator, which is two
// bytes: a host that follows its user's language may give the process a number locale with either. Notes the ones for
// which the system has no locale installed.
template <class Check>
static int checkWithDecimalSeparators(const Check& check)
{
    if (const int failed = check())
        return failed;

    for (const char* const separator : { ",", "\xD9\xAB" })
    {
        bool found = false;
        for (const char* const name : { "de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8", "German_Germany.1252", "de-DE",
                                        "fa_IR.UTF-8", "fa_IR.utf8", "fa_IR" })
        {
            found = std::setlocale(LC_NUMERIC, name) != nullptr
                 && std::strcmp(std::localeconv()->decimal_point, separator) == 0;
            if (found)
                break;
        }

        const int failed = found ? check() : 0;
        std::setlocale(LC_NUMERIC, "C");
        if (failed != 0)
        {
            d_stderr2("with the decimal separator '%s'", separator);
            return failed;
        }
        if (! found)
            d_stdout("no locale with the decimal separator '%s' here, the texts are not checked with it", separator);
    }
    return 0;
}
