// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// Makes the icon of a program from a square PNG while the program is built, see daf_add_application() in
// cmake/DAF-application.cmake:
//
//   daf_icon_converter ico FILE.png FILE.ico              every size that Windows shows
//   daf_icon_converter cpp FILE.png FILE.cpp WINDOW.hpp   a source file that gives windows the icon, for Linux
//
// Sizes that are larger than the PNG are left out.

#define STBI_ONLY_PNG
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__) && (__GNUC__ >= 6)
# pragma GCC diagnostic push
# pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
# pragma GCC diagnostic ignored "-Wmisleading-indentation"
#endif
#include "../../dgl/src/nanovg/stb_image.h"
#if defined(__GNUC__) && (__GNUC__ >= 6)
# pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

typedef std::vector<unsigned char> Bytes;

struct Picture {
    int size;
    Bytes pixels; // RGBA, not multiplied by alpha, the top row first
};

// Each new pixel is the average of the area it covers. The colour of a pixel counts by its alpha, so that
// what is transparent leaves no dark edge.
static Picture resize(const Picture& picture, const int size)
{
    Picture result = { size, Bytes(static_cast<size_t>(size) * size * 4) };
    const double step = static_cast<double>(picture.size) / size;

    for (int y = 0; y < size; ++y)
    {
        for (int x = 0; x < size; ++x)
        {
            const double left = x * step, right = left + step, top = y * step, bottom = top + step;
            double sum[4] = {}, area = 0.0;

            for (int row = static_cast<int>(top); row < picture.size && row < bottom; ++row)
            {
                const double height = std::min<double>(row + 1, bottom) - std::max<double>(row, top);
                for (int column = static_cast<int>(left); column < picture.size && column < right; ++column)
                {
                    const double width = std::min<double>(column + 1, right) - std::max<double>(column, left);
                    const unsigned char* const pixel = &picture.pixels[(static_cast<size_t>(row) * picture.size + column) * 4];
                    const double weight = width * height, alpha = weight * pixel[3];
                    for (int i = 0; i < 3; ++i)
                        sum[i] += alpha * pixel[i];
                    sum[3] += alpha;
                    area += weight;
                }
            }

            unsigned char* const pixel = &result.pixels[(static_cast<size_t>(y) * size + x) * 4];
            for (int i = 0; i < 3 && sum[3] > 0.0; ++i)
                pixel[i] = static_cast<unsigned char>(sum[i] / sum[3] + 0.5);
            pixel[3] = static_cast<unsigned char>(sum[3] / area + 0.5);
        }
    }

    return result;
}

static void append(Bytes& bytes, const unsigned long value, const int count)
{
    for (int i = 0; i < count; ++i)
        bytes.push_back(static_cast<unsigned char>(value >> (8 * i)));
}

// A bitmap as an icon has it: a header that counts the rows of the mask too, the pixels from the bottom row up,
// then a mask with a bit for each pixel that is transparent
static Bytes toIconBitmap(const Picture& picture)
{
    const int size = picture.size, maskRow = (size + 31) / 32 * 4;

    Bytes bytes;
    append(bytes, 40, 4);
    append(bytes, size, 4);
    append(bytes, size * 2, 4);
    append(bytes, 1, 2);
    append(bytes, 32, 2);
    append(bytes, 0, 4);
    append(bytes, static_cast<unsigned long>(size) * size * 4 + static_cast<unsigned long>(maskRow) * size, 4);
    append(bytes, 0, 16);

    for (int y = size; --y >= 0;)
    {
        for (int x = 0; x < size; ++x)
        {
            const unsigned char* const pixel = &picture.pixels[(static_cast<size_t>(y) * size + x) * 4];
            bytes.push_back(pixel[2]);
            bytes.push_back(pixel[1]);
            bytes.push_back(pixel[0]);
            bytes.push_back(pixel[3]);
        }
    }

    for (int y = size; --y >= 0;)
    {
        Bytes row(static_cast<size_t>(maskRow));
        for (int x = 0; x < size; ++x)
            if (picture.pixels[(static_cast<size_t>(y) * size + x) * 4 + 3] == 0)
                row[x / 8] = static_cast<unsigned char>(row[x / 8] | 0x80 >> (x % 8));
        bytes.insert(bytes.end(), row.begin(), row.end());
    }

    return bytes;
}

static std::vector<Picture> resizeAll(const Picture& picture, const std::vector<int>& sizes)
{
    std::vector<Picture> pictures;
    for (const int size : sizes)
        if (size <= picture.size)
            pictures.push_back(resize(picture, size));
    return pictures;
}

static Bytes toIco(const Picture& picture)
{
    // 16 and 32 pixels, and what they are on displays with 125, 150, 200 and 400 percent, then those of the Explorer
    const std::vector<Picture> pictures = resizeAll(picture, { 16, 20, 24, 32, 40, 48, 64, 128, 256 });

    Bytes ico, bitmaps;
    append(ico, 0, 2);
    append(ico, 1, 2);
    append(ico, pictures.size(), 2);
    const size_t start = 6 + 16 * pictures.size();
    for (const Picture& each : pictures)
    {
        const Bytes bitmap = toIconBitmap(each);
        append(ico, each.size % 256, 1);
        append(ico, each.size % 256, 1);
        append(ico, 0, 2);
        append(ico, 1, 2);
        append(ico, 32, 2);
        append(ico, bitmap.size(), 4);
        append(ico, start + bitmaps.size(), 4);
        bitmaps.insert(bitmaps.end(), bitmap.begin(), bitmap.end());
    }
    ico.insert(ico.end(), bitmaps.begin(), bitmaps.end());
    return ico;
}

static Bytes toSource(const Picture& picture, const std::string& windowHeader)
{
    std::string text = "// Made by daf_icon_converter for daf_add_application(), do not edit\n\n"
                       "#include \"" + windowHeader + "\"\n\n";

    std::string list;
    for (const Picture& each : resizeAll(picture, { 16, 24, 32, 48, 64, 128 }))
    {
        const std::string size = std::to_string(each.size), name = "kIcon" + size;
        text += "static const unsigned char " + name + "[] = {";
        for (size_t i = 0; i < each.pixels.size(); ++i)
            text += (i % 32 == 0 ? "\n" : "") + std::to_string(each.pixels[i]) + ",";
        text += "\n};\n\n";
        list += "            { " + size + ", " + size + ", " + name + " },\n";
    }

    text += "// Before main(), and so before the first window\n"
            "static const struct DefaultIcon {\n"
            "    DefaultIcon()\n"
            "    {\n"
            "        DGL_NAMESPACE::Window::setDefaultIcon({\n" + list + "        });\n"
            "    }\n"
            "} kDefaultIcon;\n";
    return Bytes(text.begin(), text.end());
}

int main(const int argc, const char* const argv[])
{
    const std::string kind = argc > 1 ? argv[1] : "";
    if (!(kind == "ico" && argc == 4) && !(kind == "cpp" && argc == 5))
    {
        std::fprintf(stderr, "usage: %s ico FILE.png FILE.ico | cpp FILE.png FILE.cpp WINDOW.hpp\n", argv[0]);
        return 1;
    }

    int width = 0, height = 0;
    unsigned char* const pixels = stbi_load(argv[2], &width, &height, nullptr, 4);
    if (pixels == nullptr || width != height || width < 16)
    {
        std::fprintf(stderr, "%s is not a square PNG of 16 pixels or more\n", argv[2]);
        stbi_image_free(pixels);
        return 1;
    }
    const Picture picture = { width, Bytes(pixels, pixels + static_cast<size_t>(width) * height * 4) };
    stbi_image_free(pixels);

    const Bytes output = kind == "ico" ? toIco(picture) : toSource(picture, argv[4]);
    std::FILE* const file = std::fopen(argv[3], "wb");
    const bool written = file != nullptr && std::fwrite(output.data(), 1, output.size(), file) == output.size();
    if (file == nullptr || std::fclose(file) != 0 || !written)
    {
        std::fprintf(stderr, "%s cannot be written\n", argv[3]);
        std::remove(argv[3]);
        return 1;
    }
    return 0;
}
