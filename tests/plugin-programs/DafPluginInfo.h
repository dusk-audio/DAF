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

#ifndef DAF_PLUGIN_INFO_H_INCLUDED
#define DAF_PLUGIN_INFO_H_INCLUDED

// The plugin the *MissingParameters tests link into themselves: a mono effect with programs and a parameter snapshot
// state. See ProgramsTestPlugin.hpp.

#define DAF_PLUGIN_BRAND     "DAF"
#define DAF_PLUGIN_NAME      "ProgramsTest"
#define DAF_PLUGIN_URI       "urn:daf:tests:programs"
#define DAF_PLUGIN_CLAP_ID   "audio.dusk.daf.tests.programs"
#define DAF_PLUGIN_BRAND_ID  Dusk
#define DAF_PLUGIN_UNIQUE_ID dPgT

#define DAF_PLUGIN_HAS_UI        0
#define DAF_PLUGIN_IS_RT_SAFE    1
#define DAF_PLUGIN_NUM_INPUTS    1
#define DAF_PLUGIN_NUM_OUTPUTS   1
#define DAF_PLUGIN_WANT_PROGRAMS 1
#define DAF_PLUGIN_WANT_STATE    1
#define DAF_PLUGIN_WANT_FULL_STATE 1

// The *MissingParametersLegacy builds leave the macro unset, to check the restore without it is unchanged.
#ifndef DAF_PROGRAMS_TEST_LEGACY_RESTORE
# define DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE 1
#endif

#endif // DAF_PLUGIN_INFO_H_INCLUDED
