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

/* The text a CLAP host shows for a value and reads back from its user (value_to_text, text_to_value), with main() as
 * the host: see plugin-text/TextTestPlugin.hpp. A list control took any number as the place in its list, another
 * spelling of a label as its first entry, and text that is no number as 0. Under a locale with a decimal comma, numbers
 * were shown and read with one. */

#define DAF_PLUGIN_TARGET_CLAP
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "plugin-text/TextTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include "plugin-text/DecimalSeparator.hpp"

#include <string>

static const void* CLAP_ABI host_get_extension(const clap_host_t*, const char*) { return nullptr; }
static void CLAP_ABI host_request(const clap_host_t*) {}

static int checkText(const clap_plugin_t* const plugin, const clap_plugin_params_t* const params)
{
    for (const TypedText& typed : kTypedTexts)
    {
        double value = -1000.0;
        DAF_ASSERT_EQUAL(params->text_to_value(plugin, typed.parameter, typed.text, &value), typed.named, typed.text);
        if (typed.named)
            DAF_ASSERT_EQUAL(value, typed.value, typed.text);
    }

    const auto textOf = [&](const uint32_t index, const double value) {
        char text[64] = {};
        return params->value_to_text(plugin, index, value, text, sizeof(text)) ? std::string(text) : std::string();
    };
    DAF_ASSERT_EQUAL(textOf(kParamThreshold, -12.5) == "-12.5 dB", true, "a number must be shown with a decimal point");
    DAF_ASSERT_EQUAL(textOf(kParamThreshold, -12.0) == "-12 dB", true, "a whole number must be shown without one");
    DAF_ASSERT_EQUAL(textOf(kParamAttack, 1.0) == "0.3 ms", true, "a list must be shown by its labels");
    DAF_ASSERT_EQUAL(textOf(kParamRelease, 0.0) == "Auto", true, "a value with a label must be shown by it");
    DAF_ASSERT_EQUAL(textOf(kParamRelease, 2.5) == "2.5 ms", true, "a value without one must be shown as a number");
    return 0;
}

int main()
{
    USE_NAMESPACE_DAF;

    const clap_host_t host = {
        CLAP_VERSION, nullptr, "DAF tests", "DAF", "", "1.0",
        host_get_extension, host_request, host_request, host_request
    };
    DAF_ASSERT_EQUAL(clap_entry.init(""), true, "clap_entry.init must succeed");
    const clap_plugin_factory_t* const factory =
        static_cast<const clap_plugin_factory_t*>(clap_entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
    DAF_ASSERT_NOT_EQUAL(factory, nullptr, "the plugin factory must be available");
    const clap_plugin_t* const plugin = factory->create_plugin(factory, &host, DAF_PLUGIN_CLAP_ID);
    DAF_ASSERT_NOT_EQUAL(plugin, nullptr, "the plugin must instantiate");
    DAF_ASSERT_EQUAL(plugin->init(plugin), true, "the plugin must initialize");
    const clap_plugin_params_t* const params =
        static_cast<const clap_plugin_params_t*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
    DAF_ASSERT_NOT_EQUAL(params, nullptr, "the plugin must have parameters");

    const int failed = checkWithDecimalSeparators([plugin, params] { return checkText(plugin, params); });

    plugin->destroy(plugin);
    clap_entry.deinit();
    return failed;
}
