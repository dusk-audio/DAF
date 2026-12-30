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

#include "DafPlugin.hpp"

#include <cstring>

START_NAMESPACE_DAF

void actInUI(uint32_t index); // EditAtCloseUI.cpp

class EditAtClosePlugin : public Plugin
{
public:
    EditAtClosePlugin()
        : Plugin(kParamCount, 0, 0),
          fValues() {}

protected:
    const char* getLabel() const override { return "EditAtClose"; }
    const char* getMaker() const override { return "DAF"; }
    const char* getLicense() const override { return "ISC"; }
    uint32_t getVersion() const override { return d_version(1, 0, 0); }

    void initParameter(const uint32_t index, Parameter& parameter) override
    {
        static const char* const names[kParamCount] = { "ended", "endedlate", "notended", "twice" };
        parameter.hints = kParameterIsAutomatable;
        parameter.name = parameter.symbol = names[index];
    }

    float getParameterValue(const uint32_t index) const override { return fValues[index]; }
    void setParameterValue(const uint32_t index, const float value) override
    {
        fValues[index] = value;
        if (d_isEqual(value, EDIT_AT_CLOSE_ACT))
            actInUI(index);
    }

    void run(const float** const inputs, float** const outputs, const uint32_t frames) override
    {
        if (outputs[0] != inputs[0])
            std::memcpy(outputs[0], inputs[0], sizeof(float) * frames);
    }

private:
    float fValues[kParamCount];
};

Plugin* createPlugin()
{
    return new EditAtClosePlugin();
}

END_NAMESPACE_DAF
