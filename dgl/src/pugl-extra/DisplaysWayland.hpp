// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

static std::vector<DGL_NAMESPACE::PuglDisplayInfo> puglPlatformDisplays(const PuglWorld* const world)
{
    std::vector<DGL_NAMESPACE::PuglDisplayInfo> displays;
    if (world == nullptr)
        return displays;

    const PuglWorldInternals* const impl = world->impl;
    for (const PuglWaylandOutput* output = impl->outputs; output != nullptr; output = output->next)
    {
        if (output->width <= 0 || output->height <= 0)
            continue;

        DGL_NAMESPACE::PuglDisplayInfo info{};
        info.bounds = {0, 0, output->width, output->height};
        info.id = output->globalName;
        info.scaleFactor = output->scale;
        info.hasPosition = false;
        displays.push_back(info);
    }
    return displays;
}
