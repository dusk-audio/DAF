// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include <libweston/libweston.h>
#include <linux/input-event-codes.h>
#include <string.h>

#include "wayland-decoration-test.h"

// Weston 9 exports these backend functions without installing their declarations.
void weston_seat_init(struct weston_seat*, struct weston_compositor*, const char*);
void weston_seat_init_pointer(struct weston_seat*);
void weston_seat_release(struct weston_seat*);
void notify_motion_absolute(struct weston_seat*, const struct timespec*, double, double);
void notify_button(struct weston_seat*, const struct timespec*, int32_t, enum wl_pointer_button_state);
void notify_pointer_frame(struct weston_seat*);

struct TestPointer {
    struct weston_seat seat;
    struct wl_listener destroy;
    struct wl_global* global;
    struct wl_protocol_logger* logger;
    struct wl_client* client;
    uint32_t serial;
    uint32_t expected;
    bool sawGeometry;
    bool sawRequest;
    bool sawMinimized;
};

static void logRequest(void* data, enum wl_protocol_logger_type direction,
                       const struct wl_protocol_logger_message* message)
{
    struct TestPointer* const test = data;
    if (direction != WL_PROTOCOL_LOGGER_REQUEST || wl_resource_get_client(message->resource) != test->client)
        return;

    const char* const interface = wl_resource_get_class(message->resource);
    const char* const name = message->message->name;
    const union wl_argument* const args = message->arguments;
    if (strcmp(interface, "xdg_surface") == 0 && strcmp(name, "set_window_geometry") == 0 &&
        args[0].i == 8 && args[1].i == 12 && args[2].i == 382 && args[3].i == 274)
        test->sawGeometry = true;

    if (strcmp(interface, "xdg_toplevel") != 0)
        return;

    if (strcmp(name, "set_minimized") == 0)
        test->sawMinimized = true;

    if (test->serial == 0)
        return;

    const char* const names[] = {"move", "resize", "show_window_menu"};
    if (strcmp(name, names[test->expected]) != 0)
        return;

    // Match the seat and the serial of the actual Weston pointer grab. Check the arguments as
    // well as receipt of the request, since Weston can silently ignore invalid interactive requests.
    test->sawRequest = args[1].u == test->serial &&
        wl_resource_get_user_data((struct wl_resource*)args[0].o) == &test->seat &&
        (test->expected != DAF_TEST_RESIZE || args[2].u == 10) && // bottom_right in xdg-shell
        (test->expected != DAF_TEST_MENU || (args[2].i == 32 && args[3].i == 32));
}

static void press(struct wl_client* client, struct wl_resource* control, struct wl_resource* surfaceResource,
                  uint32_t expected)
{
    (void)client;
    struct TestPointer* const test = wl_resource_get_user_data(control);
    struct weston_surface* const surface = wl_resource_get_user_data(surfaceResource);
    if (test->serial || expected > DAF_TEST_MENU || wl_list_empty(&surface->views) || !test->sawGeometry) {
        wl_resource_post_error(control, 0, "expected mapped surface with (8,12,382,274) window geometry");
        return;
    }

    struct weston_view* view = NULL;
    view = wl_container_of(surface->views.next, view, surface_link);
    if (!weston_view_is_mapped(view)) {
        wl_resource_post_error(control, 0, "surface view has not been mapped");
        return;
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    struct weston_pointer* const pointer = weston_seat_get_pointer(&test->seat);
    float x, y;
    weston_view_update_transform(view);
    weston_view_to_global_float(view, 32, 32, &x, &y);
    notify_motion_absolute(&test->seat, &now, x, y);
    weston_pointer_set_focus(pointer, view, wl_fixed_from_int(32), wl_fixed_from_int(32));
    notify_button(&test->seat, &now, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
    notify_pointer_frame(&test->seat);
    test->serial = pointer->grab_serial;
    test->expected = expected;
    test->sawRequest = false;
}

static void verifyAndRelease(struct wl_client* client, struct wl_resource* control)
{
    (void)client;
    struct TestPointer* const test = wl_resource_get_user_data(control);
    if (!test->serial || !test->sawRequest) {
        wl_resource_post_error(control, 0, "expected interactive request with press serial %u", test->serial);
        return;
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    notify_button(&test->seat, &now, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
    notify_pointer_frame(&test->seat);
    test->serial = 0;
}

static void verifyMinimized(struct wl_client* client, struct wl_resource* control)
{
    (void)client;
    struct TestPointer* const test = wl_resource_get_user_data(control);
    if (!test->sawMinimized)
        wl_resource_post_error(control, 0, "expected xdg_toplevel.set_minimized");
    test->sawMinimized = false;
}

static const struct {
    void (*press)(struct wl_client*, struct wl_resource*, struct wl_resource*, uint32_t);
    void (*verifyAndRelease)(struct wl_client*, struct wl_resource*);
    void (*verifyMinimized)(struct wl_client*, struct wl_resource*);
} pointerImplementation = {press, verifyAndRelease, verifyMinimized};

static void bindPointer(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct TestPointer* const test = data;
    struct wl_resource* const resource = wl_resource_create(client, &dafTestPointer, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    test->client = client;
    wl_resource_set_implementation(resource, &pointerImplementation, test, NULL);
}

static void destroyTestPointer(struct wl_listener* listener, void* data)
{
    (void)data;
    struct TestPointer* const test = wl_container_of(listener, test, destroy);
    wl_protocol_logger_destroy(test->logger);
    wl_global_destroy(test->global);
    weston_seat_release(&test->seat);
}

WL_EXPORT int wet_module_init(struct weston_compositor* compositor, int* argc, char* argv[])
{
    (void)argc;
    (void)argv;
    static struct TestPointer test;
    test.global = wl_global_create(compositor->wl_display, &dafTestPointer, 1, &test, bindPointer);
    if (!test.global)
        return -1;
    test.logger = wl_display_add_protocol_logger(compositor->wl_display, logRequest, &test);
    if (!test.logger) {
        wl_global_destroy(test.global);
        return -1;
    }
    weston_seat_init(&test.seat, compositor, "daf-test-seat");
    weston_seat_init_pointer(&test.seat);
    test.destroy.notify = destroyTestPointer;
    wl_signal_add(&compositor->destroy_signal, &test.destroy);
    return 0;
}
