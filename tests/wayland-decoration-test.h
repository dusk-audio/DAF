// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#pragma once

#include <wayland-util.h>

// Private protocol shared by the test client and its headless Weston module.
enum DafDecorationRequest { DAF_TEST_MOVE, DAF_TEST_RESIZE, DAF_TEST_MENU };
enum DafPointerRequest { DAF_TEST_PRESS, DAF_TEST_VERIFY_AND_RELEASE, DAF_TEST_VERIFY_MINIMIZED };

static const struct wl_interface* dafTestPressTypes[] = {&wl_surface_interface, NULL};
static const struct wl_message dafTestPointerRequests[] = {
    {"press", "ou", dafTestPressTypes},
    {"verify_and_release", "", NULL},
    {"verify_minimized", "", NULL},
};
static const struct wl_interface dafTestPointer = {
    "daf_test_pointer", 1, 3, dafTestPointerRequests, 0, NULL,
};
