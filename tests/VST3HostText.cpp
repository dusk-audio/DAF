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

/* The text a VST3 host shows for a value and reads back from its user (getParamStringByValue, getParamValueByString),
 * with main() as the host: as CLAPHostText, on the same texts (plugin-text/TextTestPlugin.hpp). */

#define DAF_PLUGIN_TARGET_VST3
#define DAF_TEST_NO_DGL

#include "tests.hpp"
#include "plugin-text/TextTestPlugin.hpp"
#include "daf/DafPluginMain.cpp"

#include "plugin-text/DecimalSeparator.hpp"

#include <cmath>
#include <cstring>
#include <string>

static int checkText(v3_edit_controller_cpp** const controller)
{
    for (const TypedText& typed : kTypedTexts)
    {
        // the wrapper's strings are ASCII only (strncpy_utf8)
        if (std::strstr(typed.text, "\xD9\xAB") != nullptr)
            continue;

        const v3_param_id id = static_cast<v3_param_id>(kVst3InternalParameterCount + typed.parameter);
        v3_str_128 text = {};
        strncpy_utf16(text, typed.text, 128);
        double normalized = -1.0;
        const v3_result result = (*controller)->ctrl.get_parameter_value_for_string(controller, id, text, &normalized);
        DAF_ASSERT_EQUAL(result, typed.named ? V3_OK : V3_INVALID_ARG, typed.text);
        if (typed.named)
            DAF_ASSERT_EQUAL(std::abs((*controller)->ctrl.normalised_parameter_to_plain(controller, id, normalized)
                                      - typed.value) < 1e-4, true, typed.text);
    }

    const auto textOf = [controller](const uint32_t index, const double value) {
        const v3_param_id id = static_cast<v3_param_id>(kVst3InternalParameterCount + index);
        v3_str_128 text = {};
        std::string ascii;
        const double normalized = (*controller)->ctrl.plain_parameter_to_normalised(controller, id, value);
        if ((*controller)->ctrl.get_parameter_string_for_value(controller, id, normalized, text) == V3_OK)
            for (uint32_t i = 0; i < 128 && text[i] != 0; ++i)
                ascii += static_cast<char>(text[i]);
        return ascii;
    };
    DAF_ASSERT_EQUAL(textOf(kParamThreshold, -12.5) == "-12.5", true, "a number must be shown with a decimal point");
    DAF_ASSERT_EQUAL(textOf(kParamThreshold, -12.0) == "-12", true, "a whole number must be shown without one");
    DAF_ASSERT_EQUAL(textOf(kParamAttack, 1.0) == "0.3 ms", true, "a list must be shown by its labels");
    DAF_ASSERT_EQUAL(textOf(kParamRelease, 0.0) == "Auto", true, "a value with a label must be shown by it");
    DAF_ASSERT_EQUAL(textOf(kParamRelease, 2.5) == "2.5", true, "a value without one must be shown as a number");
    return 0;
}

int main()
{
    USE_NAMESPACE_DAF;

   #if defined(DAF_OS_WINDOWS)
    DAF_ASSERT_EQUAL(InitDll(), true, "InitDll must succeed");
   #elif defined(DAF_OS_MAC)
    DAF_ASSERT_EQUAL(bundleEntry(nullptr), true, "bundleEntry must succeed");
   #else
    DAF_ASSERT_EQUAL(ModuleEntry(nullptr), true, "ModuleEntry must succeed");
   #endif

    v3_plugin_factory_cpp** const factory = (v3_plugin_factory_cpp**)GetPluginFactory();
    DAF_ASSERT_NOT_EQUAL(factory, nullptr, "GetPluginFactory must return the factory");
    v3_class_info info = {};
    DAF_ASSERT_EQUAL((*factory)->v1.get_class_info(factory, 0, &info), V3_OK, "get_class_info must succeed");
    v3_component_cpp** component = nullptr;
    DAF_ASSERT_EQUAL((*factory)->v1.create_instance(factory, info.class_id, v3_component_iid, (void**)&component), V3_OK,
                     "the component must instantiate");
    DAF_ASSERT_EQUAL(v3_cpp_obj_initialize(component, nullptr), V3_OK, "the component must initialize");
    v3_edit_controller_cpp** controller = nullptr;
    DAF_ASSERT_EQUAL(v3_cpp_obj_query_interface(component, v3_edit_controller_iid, &controller), V3_OK,
                     "the component must have an edit controller");

    const int failed = checkWithDecimalSeparators([controller] { return checkText(controller); });

    v3_cpp_obj_unref(controller);
    v3_cpp_obj_terminate(component);
    v3_cpp_obj_unref(component);
    return failed;
}
