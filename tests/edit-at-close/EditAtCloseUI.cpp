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

#include "DafUI.hpp"

START_NAMESPACE_DAF

class EditAtCloseUI : public UI
{
public:
    EditAtCloseUI()
        : UI(64, 64),
          fEdited(false) {}

    ~EditAtCloseUI() override
    {
        editParameter(kParamEndedLate, false);
        editParameter(kParamTwice, false);
    }

protected:
    // the plugin side sends every value once the two are connected, so from here on edits reach the host
    void parameterChanged(uint32_t, float) override
    {
        if (fEdited)
            return;
        fEdited = true;

        editParameter(kParamEnded, true);
        setParameterValue(kParamEnded, 0.5f);
        editParameter(kParamEnded, false);

        editParameter(kParamEndedLate, true);
        setParameterValue(kParamEndedLate, 0.5f);

        editParameter(kParamNotEnded, true);

        editParameter(kParamTwice, true);
        editParameter(kParamTwice, true);
    }

    void onDisplay() override {}

private:
    bool fEdited;
};

UI* createUI()
{
    return new EditAtCloseUI();
}

END_NAMESPACE_DAF
