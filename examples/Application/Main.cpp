// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// A desktop application with a name, a version and an icon, see CMakeLists.txt. Its window shows two files that are
// built into the program. A click gives the window another icon, and the next click brings the first one back.

#include "Application.hpp"
#include "NanoVG.hpp"

#include "Assets.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

START_NAMESPACE_DGL

static const uint kWidth = 520;
static const uint kHeight = 220;

class ExampleWindow : public NanoStandaloneWindow
{
public:
    explicit ExampleWindow(Application& app)
        : NanoStandaloneWindow(app),
          picture(createImageFromMemory(Assets::icon_png.data, static_cast<uint>(Assets::icon_png.size),
                                        IMAGE_GENERATE_MIPMAPS)),
          message("Click to change the icon of this window."),
          hasOtherIcon(false)
    {
        loadSharedResources();
        setTitle("DAF Example");
        onScaleFactorChanged(getScaleFactor());
        done();
    }

protected:
    void onScaleFactorChanged(const double scaleFactor) override
    {
        setSize(d_roundToUnsignedInt(kWidth * scaleFactor), d_roundToUnsignedInt(kHeight * scaleFactor));
    }

    void onNanoDisplay() override
    {
        const float scaleFactor = static_cast<float>(getScaleFactor());
        scale(scaleFactor, scaleFactor);

        beginPath();
        rect(0, 0, kWidth, kHeight);
        fillColor(Color(28, 26, 36));
        fill();

        beginPath();
        rect(20, 46, 128, 128);
        fillPaint(imagePattern(20, 46, 128, 128, 0, picture, 1));
        fill();

        fontSize(15);
        textAlign(ALIGN_LEFT | ALIGN_TOP);
        fillColor(Color(235, 230, 225));
        const char* const about = reinterpret_cast<const char*>(Assets::about_txt.data);
        textBox(168, 40, kWidth - 188, about, about + Assets::about_txt.size);

        fillColor(Color(246, 146, 84));
        text(168, kHeight - 44, message, nullptr);
    }

    bool onMouse(const MouseEvent& event) override
    {
        if (event.button != kMouseButtonLeft || !event.press)
            return false;

        if (setIcon(hasOtherIcon ? std::vector<WindowIcon>() : drawDiscs()))
            hasOtherIcon = !hasOtherIcon;
        else
            message = "On this system, windows have no icon of their own.";
        repaint();
        return true;
    }

private:
    const NanoImage picture;
    const char* message;
    bool hasOtherIcon;
    std::vector<uchar> pixels[6];

    // One disc for each size that the desktop could ask for
    std::vector<WindowIcon> drawDiscs()
    {
        static const uint sizes[] = { 16, 24, 32, 48, 64, 128 };
        std::vector<WindowIcon> icon;
        for (uint i = 0; i < 6; ++i)
        {
            const uint size = sizes[i];
            const float middle = static_cast<float>(size) / 2;
            pixels[i].resize(size * size * 4);
            for (uint y = 0; y < size; ++y)
            {
                for (uint x = 0; x < size; ++x)
                {
                    const float distance = std::hypot(static_cast<float>(x) + 0.5f - middle,
                                                      static_cast<float>(y) + 0.5f - middle);
                    uchar* const pixel = &pixels[i][(y * size + x) * 4];
                    pixel[0] = 246;
                    pixel[1] = 146;
                    pixel[2] = 84;
                    pixel[3] = static_cast<uchar>(255 * std::min(std::max(middle - distance, 0.0f), 1.0f));
                }
            }
            icon.push_back({ size, size, pixels[i].data() });
        }
        return icon;
    }
};

END_NAMESPACE_DGL

int main()
{
    USE_NAMESPACE_DGL;
    Application app;
    // Linux desktops find the name and the icon of the application by this, in com.dusk-audio.daf-example.desktop.
    app.setClassName("com.dusk-audio.daf-example");
    ExampleWindow window(app);
    window.show();
    app.exec();
    return 0;
}
