#define _POSIX_C_SOURCE 200809L

#include "gelatin.h"

#include <xcb/composite.h>
#include <xcb/damage.h>
#include <xcb/render.h>
#include <xcb/shape.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GELATIN_MAX_WINDOWS 4096
#define GELATIN_MAX_WINDOW_DEPTH 64

typedef struct {
    xcb_window_t window;
    xcb_damage_damage_t damage;
} GelatinTrackedWindow;

static xcb_connection_t *g_conn;
static xcb_screen_t *g_screen;
static xcb_window_t g_root;
static xcb_window_t g_overlay;
static xcb_window_t g_selection_window;
static xcb_atom_t g_selection_atom;
static xcb_render_picture_t g_overlay_picture;
static xcb_render_picture_t g_back_picture;
static xcb_pixmap_t g_back_pixmap;
static xcb_render_picture_t g_root_picture;
static xcb_render_pictformat_t g_root_format;
static xcb_render_query_pict_formats_reply_t *g_formats;
static GelatinTrackedWindow g_tracked_windows[GELATIN_MAX_WINDOWS];
static size_t g_tracked_window_count;
static uint8_t g_damage_event;
static bool g_active;
static bool g_redirected;

static xcb_render_pictformat_t format_for_visual(xcb_visualid_t visual)
{
    if (!g_formats) return XCB_NONE;

    xcb_render_pictscreen_iterator_t screens =
        xcb_render_query_pict_formats_screens_iterator(g_formats);
    for (; screens.rem; xcb_render_pictscreen_next(&screens)) {
        xcb_render_pictdepth_iterator_t depths =
            xcb_render_pictscreen_depths_iterator(screens.data);
        for (; depths.rem; xcb_render_pictdepth_next(&depths)) {
            xcb_render_pictvisual_iterator_t visuals =
                xcb_render_pictdepth_visuals_iterator(depths.data);
            for (; visuals.rem; xcb_render_pictvisual_next(&visuals)) {
                if (visuals.data->visual == visual)
                    return visuals.data->format;
            }
        }
    }
    return XCB_NONE;
}

static bool has_extension(const xcb_query_extension_reply_t *extension)
{
    return extension && extension->present;
}

static void track_drawable(xcb_window_t window)
{
    if (!g_active || window == XCB_NONE ||
        g_tracked_window_count >= GELATIN_MAX_WINDOWS)
        return;

    for (size_t i = 0; i < g_tracked_window_count; i++)
        if (g_tracked_windows[i].window == window) return;

    xcb_get_window_attributes_reply_t *attributes = xcb_get_window_attributes_reply(
        g_conn, xcb_get_window_attributes(g_conn, window), NULL);
    if (!attributes) return;

    /* Watch this window for child creation/destruction as well. This lets us
       discover widgets created after their parent was first mapped. Preserve
       any event selections Gelatin already made on this connection. */
    uint32_t event_mask = attributes->your_event_mask |
                          XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;
    xcb_change_window_attributes(g_conn, window, XCB_CW_EVENT_MASK,
                                 &event_mask);

    GelatinTrackedWindow *tracked =
        &g_tracked_windows[g_tracked_window_count++];
    tracked->window = window;
    tracked->damage = XCB_NONE;

    /* InputOnly windows can contain children but are not drawable. We still
       select SubstructureNotify on them above, but only InputOutput windows
       get a Damage object. */
    if (attributes->_class == XCB_WINDOW_CLASS_INPUT_OUTPUT) {
        tracked->damage = xcb_generate_id(g_conn);
        xcb_damage_create(g_conn, tracked->damage, window,
                          XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
    }

    free(attributes);
}

static void track_window_tree(xcb_window_t window, unsigned int depth)
{
    if (window == XCB_NONE || depth > GELATIN_MAX_WINDOW_DEPTH ||
        window == g_overlay || window == g_selection_window)
        return;

    track_drawable(window);

    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(
        g_conn, xcb_query_tree(g_conn, window), NULL);
    if (!tree) return;

    int count = xcb_query_tree_children_length(tree);
    xcb_window_t *children = xcb_query_tree_children(tree);
    for (int i = 0; i < count; i++)
        track_window_tree(children[i], depth + 1);

    free(tree);
}

static void track_root_children(void)
{
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(
        g_conn, xcb_query_tree(g_conn, g_root), NULL);
    if (!tree) return;

    int count = xcb_query_tree_children_length(tree);
    xcb_window_t *children = xcb_query_tree_children(tree);
    for (int i = 0; i < count; i++)
        track_window_tree(children[i], 0);

    free(tree);
}

static void untrack_drawable(xcb_window_t window)
{
    for (size_t i = 0; i < g_tracked_window_count; i++) {
        if (g_tracked_windows[i].window != window) continue;

        if (g_tracked_windows[i].damage != XCB_NONE)
            xcb_damage_destroy(g_conn, g_tracked_windows[i].damage);

        g_tracked_window_count--;
        if (i != g_tracked_window_count)
            g_tracked_windows[i] = g_tracked_windows[g_tracked_window_count];
        return;
    }
}

static void repaint_window(xcb_window_t window)
{
    xcb_get_window_attributes_reply_t *attributes = xcb_get_window_attributes_reply(
        g_conn, xcb_get_window_attributes(g_conn, window), NULL);
    if (!attributes || attributes->map_state != XCB_MAP_STATE_VIEWABLE) {
        free(attributes);
        return;
    }

    xcb_render_pictformat_t format = format_for_visual(attributes->visual);
    free(attributes);
    if (format == XCB_NONE) return;

    xcb_get_geometry_reply_t *geometry = xcb_get_geometry_reply(
        g_conn, xcb_get_geometry(g_conn, window), NULL);
    if (!geometry) return;

    xcb_translate_coordinates_reply_t *position = xcb_translate_coordinates_reply(
        g_conn, xcb_translate_coordinates(g_conn, window, g_root, 0, 0), NULL);
    if (!position) {
        free(geometry);
        return;
    }

    xcb_pixmap_t pixmap = xcb_generate_id(g_conn);
    xcb_composite_name_window_pixmap(g_conn, window, pixmap);
    xcb_render_picture_t picture = xcb_generate_id(g_conn);
    xcb_render_create_picture(g_conn, picture, pixmap, format, 0, NULL);

    int16_t x = position->dst_x;
    int16_t y = position->dst_y;
    uint16_t width = geometry->width;
    uint16_t height = geometry->height;

    xcb_render_composite(g_conn, XCB_RENDER_PICT_OP_OVER,
                         picture, XCB_NONE, g_back_picture,
                         0, 0, 0, 0, x, y, width, height);

    xcb_render_free_picture(g_conn, picture);
    xcb_free_pixmap(g_conn, pixmap);
    free(position);
    free(geometry);
}

void gelatin_repaint(void)
{
    if (!g_active) return;

    /* Render into an off-screen pixmap so the visible overlay never shows
       the intermediate cleared frame. Present only after every window has
       been composited. marshmallowWM currently uses a plain black background. */
    const xcb_render_color_t background = {
        .red = 0x0000,
        .green = 0x0000,
        .blue = 0x0000,
        .alpha = 0xffff
    };
    const xcb_rectangle_t full_screen = {
        .x = 0,
        .y = 0,
        .width = g_screen->width_in_pixels,
        .height = g_screen->height_in_pixels
    };
    xcb_render_fill_rectangles(g_conn, XCB_RENDER_PICT_OP_SRC,
                               g_back_picture, background,
                               1, &full_screen);

    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(
        g_conn, xcb_query_tree(g_conn, g_root), NULL);
    if (tree) {
        int count = xcb_query_tree_children_length(tree);
        xcb_window_t *children = xcb_query_tree_children(tree);
        for (int i = 0; i < count; i++) {
            /* The overlay is itself a root child. Including it here causes
               feedback: each frame composites the previous frame back onto
               the destination, leaving trails while windows move. */
            if (children[i] == g_overlay || children[i] == g_selection_window)
                continue;
            track_window_tree(children[i], 0);
            repaint_window(children[i]);
        }
        free(tree);
    }

    /* Publish the completed frame in one server-side copy. */
    xcb_render_composite(g_conn, XCB_RENDER_PICT_OP_SRC,
                         g_back_picture, XCB_NONE, g_overlay_picture,
                         0, 0, 0, 0, 0, 0,
                         g_screen->width_in_pixels,
                         g_screen->height_in_pixels);
    xcb_flush(g_conn);
}

bool gelatin_init(xcb_connection_t *connection, xcb_screen_t *screen)
{
    g_conn = connection;
    g_screen = screen;
    g_root = screen->root;

    const xcb_query_extension_reply_t *composite =
        xcb_get_extension_data(g_conn, &xcb_composite_id);
    const xcb_query_extension_reply_t *damage =
        xcb_get_extension_data(g_conn, &xcb_damage_id);
    const xcb_query_extension_reply_t *render =
        xcb_get_extension_data(g_conn, &xcb_render_id);
    const xcb_query_extension_reply_t *shape =
        xcb_get_extension_data(g_conn, &xcb_shape_id);
    if (!has_extension(composite) || !has_extension(damage) ||
        !has_extension(render) || !has_extension(shape)) {
        fprintf(stderr, "marshmallowwm: gelatin: XComposite, XDamage, XRender or XShape is unavailable\n");
        return false;
    }

    xcb_shape_query_version_reply_t *shape_version =
        xcb_shape_query_version_reply(g_conn, xcb_shape_query_version(g_conn), NULL);
    if (!shape_version || shape_version->major_version < 1 ||
        (shape_version->major_version == 1 && shape_version->minor_version < 1)) {
        free(shape_version);
        fprintf(stderr, "marshmallowwm: gelatin: XShape 1.1 or newer is required for click-through overlays\n");
        return false;
    }
    free(shape_version);

    xcb_composite_query_version_reply_t *composite_version =
        xcb_composite_query_version_reply(g_conn,
            xcb_composite_query_version(g_conn, 0, 4), NULL);
    xcb_damage_query_version_reply_t *damage_version =
        xcb_damage_query_version_reply(g_conn,
            xcb_damage_query_version(g_conn, 1, 1), NULL);
    if (!composite_version || !damage_version) {
        free(composite_version);
        free(damage_version);
        fprintf(stderr, "marshmallowwm: gelatin: could not query extension versions\n");
        return false;
    }
    free(composite_version);
    free(damage_version);

    const xcb_query_extension_reply_t *damage_extension = damage;
    g_damage_event = damage_extension->first_event + XCB_DAMAGE_NOTIFY;

    g_formats = xcb_render_query_pict_formats_reply(
        g_conn, xcb_render_query_pict_formats(g_conn), NULL);
    if (!g_formats) {
        fprintf(stderr, "marshmallowwm: gelatin: could not query XRender formats\n");
        return false;
    }
    g_root_format = format_for_visual(g_screen->root_visual);
    if (g_root_format == XCB_NONE) {
        fprintf(stderr, "marshmallowwm: gelatin: no XRender format for root visual\n");
        return false;
    }

    xcb_intern_atom_reply_t *selection = xcb_intern_atom_reply(
        g_conn, xcb_intern_atom(g_conn, 0, 13, "_NET_WM_CM_S0"), NULL);
    if (!selection) {
        fprintf(stderr, "marshmallowwm: gelatin: could not create compositor selection atom\n");
        return false;
    }
    g_selection_atom = selection->atom;
    free(selection);

    xcb_get_selection_owner_reply_t *previous_owner = xcb_get_selection_owner_reply(
        g_conn, xcb_get_selection_owner(g_conn, g_selection_atom), NULL);
    bool selection_is_free = previous_owner && previous_owner->owner == XCB_NONE;
    free(previous_owner);
    if (!selection_is_free) {
        fprintf(stderr, "marshmallowwm: gelatin: another compositor already owns _NET_WM_CM_S0\n");
        return false;
    }

    g_selection_window = xcb_generate_id(g_conn);
    xcb_create_window(g_conn, XCB_COPY_FROM_PARENT, g_selection_window,
        g_root, -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
        XCB_COPY_FROM_PARENT, 0, NULL);
    xcb_set_selection_owner(g_conn, g_selection_window,
                            g_selection_atom, XCB_CURRENT_TIME);
    xcb_get_selection_owner_reply_t *owner = xcb_get_selection_owner_reply(
        g_conn, xcb_get_selection_owner(g_conn, g_selection_atom), NULL);
    bool owns_selection = owner && owner->owner == g_selection_window;
    free(owner);
    if (!owns_selection) {
        fprintf(stderr, "marshmallowwm: gelatin: another compositor owns _NET_WM_CM_S0\n");
        return false;
    }

    xcb_composite_redirect_subwindows(g_conn, g_root,
                                      XCB_COMPOSITE_REDIRECT_MANUAL);
    g_redirected = true;
    xcb_composite_get_overlay_window_reply_t *overlay =
        xcb_composite_get_overlay_window_reply(g_conn,
            xcb_composite_get_overlay_window(g_conn, g_root), NULL);
    if (!overlay) {
        fprintf(stderr, "marshmallowwm: gelatin: could not acquire overlay window\n");
        xcb_composite_unredirect_subwindows(g_conn, g_root,
                                            XCB_COMPOSITE_REDIRECT_MANUAL);
        g_redirected = false;
        xcb_set_selection_owner(g_conn, XCB_WINDOW_NONE,
                                g_selection_atom, XCB_CURRENT_TIME);
        xcb_destroy_window(g_conn, g_selection_window);
        g_selection_window = XCB_NONE;
        return false;
    }
    g_overlay = overlay->overlay_win;
    free(overlay);

    /* The Composite overlay is above the desktop. An empty ShapeInput
       region makes it transparent to pointer hit-testing while preserving
       its bounding/clip shapes for rendering. Use the core Shape request
       directly and check the server response instead of assuming it worked. */
    xcb_void_cookie_t input_shape_cookie = xcb_shape_rectangles_checked(
        g_conn, XCB_SHAPE_SO_SET, XCB_SHAPE_SK_INPUT,
        XCB_CLIP_ORDERING_UNSORTED, g_overlay, 0, 0, 0, NULL);
    xcb_generic_error_t *input_shape_error =
        xcb_request_check(g_conn, input_shape_cookie);
    if (input_shape_error) {
        fprintf(stderr,
            "marshmallowwm: gelatin: could not make overlay click-through "
            "(X error %u, major %u, minor %u); disabling compositor\n",
            input_shape_error->error_code,
            input_shape_error->major_code,
            input_shape_error->minor_code);
        free(input_shape_error);
        xcb_composite_release_overlay_window(g_conn, g_root);
        xcb_composite_unredirect_subwindows(g_conn, g_root,
                                            XCB_COMPOSITE_REDIRECT_MANUAL);
        g_redirected = false;
        xcb_set_selection_owner(g_conn, XCB_WINDOW_NONE,
                                g_selection_atom, XCB_CURRENT_TIME);
        xcb_destroy_window(g_conn, g_selection_window);
        g_selection_window = XCB_NONE;
        xcb_flush(g_conn);
        return false;
    }

    g_root_picture = xcb_generate_id(g_conn);
    xcb_render_create_picture(g_conn, g_root_picture, g_root,
                              g_root_format, 0, NULL);
    g_overlay_picture = xcb_generate_id(g_conn);
    xcb_render_create_picture(g_conn, g_overlay_picture, g_overlay,
                              g_root_format, 0, NULL);

    /* Same depth/format as the root, used as the hidden frame buffer. */
    g_back_pixmap = xcb_generate_id(g_conn);
    xcb_create_pixmap(g_conn, g_screen->root_depth, g_back_pixmap, g_root,
                      g_screen->width_in_pixels, g_screen->height_in_pixels);
    g_back_picture = xcb_generate_id(g_conn);
    xcb_render_create_picture(g_conn, g_back_picture, g_back_pixmap,
                              g_root_format, 0, NULL);

    g_active = true;
    track_root_children();
    gelatin_repaint();
    fprintf(stderr, "marshmallowwm: gelatin: compositor started\n");
    return true;
}

bool gelatin_handle_event(xcb_generic_event_t *event)
{
    if (!g_active || !event) return false;
    uint8_t type = event->response_type & (uint8_t)~0x80;
    if (type == XCB_DESTROY_NOTIFY) {
        const xcb_destroy_notify_event_t *destroy =
            (const xcb_destroy_notify_event_t *)event;
        untrack_drawable(destroy->window);
        return false;
    }

    if (type != g_damage_event) return false;

    xcb_damage_notify_event_t *damage = (xcb_damage_notify_event_t *)event;
    xcb_damage_subtract(g_conn, damage->damage, XCB_NONE, XCB_NONE);
    gelatin_repaint();
    return true;
}

void gelatin_shutdown(void)
{
    if (!g_conn) return;

    if (g_active) {
        for (size_t i = 0; i < g_tracked_window_count; i++) {
            if (g_tracked_windows[i].damage != XCB_NONE)
                xcb_damage_destroy(g_conn, g_tracked_windows[i].damage);
        }
        g_tracked_window_count = 0;
        xcb_render_free_picture(g_conn, g_overlay_picture);
        xcb_render_free_picture(g_conn, g_back_picture);
        xcb_free_pixmap(g_conn, g_back_pixmap);
        xcb_render_free_picture(g_conn, g_root_picture);
        xcb_composite_release_overlay_window(g_conn, g_root);
    }
    if (g_redirected) {
        xcb_composite_unredirect_subwindows(g_conn, g_root,
                                            XCB_COMPOSITE_REDIRECT_MANUAL);
        g_redirected = false;
    }
    if (g_selection_window) {
        xcb_set_selection_owner(g_conn, XCB_WINDOW_NONE,
                                g_selection_atom, XCB_CURRENT_TIME);
        xcb_destroy_window(g_conn, g_selection_window);
    }
    free(g_formats);
    g_formats = NULL;
    g_active = false;
    xcb_flush(g_conn);
    g_conn = NULL;
}
