#define _POSIX_C_SOURCE 200809L

#include <xcb/xcb.h>
#include <xcb/xcb_keysyms.h>
#include "gelatin.h"
#include <X11/keysym.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <unistd.h>

#define MAX_CLIENTS 1024
#define WORKSPACE_COUNT 9
#define MAX_AUTOSTART 32
#define MAX_AUTOSTART_COMMAND 512

typedef struct {
    xcb_window_t window;
    uint32_t workspace;
    uint32_t ignore_unmap;
    bool hidden;
    bool fullscreen;
    int16_t old_x, old_y;
    uint16_t old_width, old_height;
    uint16_t old_border;
} Client;

typedef struct {
    uint32_t border_width;
    uint32_t focused_border;
    uint32_t unfocused_border;
    bool center_new_windows;
    bool compositor;
    uint16_t modkey;
    char terminal[256];
    char autostart[MAX_AUTOSTART][MAX_AUTOSTART_COMMAND];
    size_t autostart_count;
} Config;

typedef enum {
    ACTION_TERMINAL,
    ACTION_CLOSE,
    ACTION_KILL,
    ACTION_FULLSCREEN,
    ACTION_FOCUS_NEXT,
    ACTION_EXEC,
    ACTION_SWITCH_WORKSPACE
} Action;

#define MAX_KEYBINDS 64
#define MAX_DEFAULT_KEYBINDS (6 + WORKSPACE_COUNT)
#define MAX_KEYBIND_COMMAND 512

typedef struct {
    xcb_keysym_t keysym;
    uint16_t modifiers;
    Action action;
    uint32_t workspace;
    char command[MAX_KEYBIND_COMMAND];
} Keybind;
static Keybind keybinds[MAX_KEYBINDS];
static size_t keybind_count;

typedef struct {
    xcb_atom_t wm_protocols;
    xcb_atom_t wm_delete_window;
    xcb_atom_t wm_state;
    xcb_atom_t wm_s0;
    xcb_atom_t net_supported;
    xcb_atom_t net_supporting_wm_check;
    xcb_atom_t net_wm_name;
    xcb_atom_t utf8_string;
    xcb_atom_t net_client_list;
    xcb_atom_t net_active_window;
    xcb_atom_t net_wm_state;
    xcb_atom_t net_wm_state_fullscreen;
    xcb_atom_t net_number_of_desktops;
    xcb_atom_t net_current_desktop;
    xcb_atom_t net_wm_desktop;
} Atoms;

static xcb_connection_t *conn;
static xcb_screen_t *screen;
static xcb_window_t root;
static xcb_key_symbols_t *keysyms;
static Client clients[MAX_CLIENTS];
static size_t client_count;
static Config config = {
    .border_width = 2,
    .focused_border = 0x8ec07c,
    .unfocused_border = 0x3c3836,
    .center_new_windows = true,
    .compositor = true,
    .modkey = XCB_MOD_MASK_4,
    .terminal = "xterm"
};
static Atoms atoms;
static xcb_window_t focused;
static uint32_t current_workspace;
static xcb_window_t moving_window;
static int16_t drag_x, drag_y;
static int16_t win_x, win_y;
static uint16_t win_width, win_height;
static bool resizing;
static bool running = true;

static void die(const char *message) {
    fprintf(stderr, "marshmallowwm: %s\n", message);
    exit(EXIT_FAILURE);
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' ||
                       end[-1] == '\r' || end[-1] == '\n')) {
        *--end = '\0';
    }
    return s;
}

static uint32_t parse_colour(const char *s, uint32_t fallback) {
    if (*s == '#') s++;
    if (strlen(s) != 6) return fallback;
    char *end = NULL;
    errno = 0;
    unsigned long value = strtoul(s, &end, 16);
    if (errno || !end || *end || value > 0xffffffUL) return fallback;
    return (uint32_t)value;
}

static xcb_keysym_t parse_keysym(const char *name) {
    if (!name || !*name) return XCB_NO_SYMBOL;
    if (strlen(name) == 1) {
        unsigned char c = (unsigned char)name[0];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            return (xcb_keysym_t)c;
        if (c >= 'A' && c <= 'Z') return (xcb_keysym_t)(c - 'A' + 'a');
    }
    if (name[0] == 'F' && name[1]) {
        char *end = NULL;
        long n = strtol(name + 1, &end, 10);
        if (end && !*end && n >= 1 && n <= 12)
            return (xcb_keysym_t)(XK_F1 + n - 1);
    }
    struct { const char *name; xcb_keysym_t sym; } names[] = {
        {"Return", XK_Return}, {"Enter", XK_Return}, {"Tab", XK_Tab},
        {"space", XK_space}, {"Escape", XK_Escape}, {"BackSpace", XK_BackSpace},
        {"Delete", XK_Delete}, {"Home", XK_Home}, {"End", XK_End},
        {"Page_Up", XK_Page_Up}, {"Page_Down", XK_Page_Down},
        {"Left", XK_Left}, {"Right", XK_Right}, {"Up", XK_Up}, {"Down", XK_Down},
        {"Print", XK_Print}, {"Pause", XK_Pause}, {"Insert", XK_Insert}
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcmp(name, names[i].name)) return names[i].sym;
    return XCB_NO_SYMBOL;
}

static bool parse_keybind(const char *value, Keybind *out) {
    char copy[768];
    if (!value || strlen(value) >= sizeof(copy)) return false;
    snprintf(copy, sizeof(copy), "%s", value);

    char *cursor = trim(copy);
    char *combo = cursor;
    while (*cursor && *cursor != ' ' && *cursor != '\t') cursor++;
    if (!*cursor) return false;
    *cursor++ = '\0';
    while (*cursor == ' ' || *cursor == '\t') cursor++;

    char *action_text = cursor;
    while (*cursor && *cursor != ' ' && *cursor != '\t') cursor++;
    char *command = NULL;
    if (*cursor) {
        *cursor++ = '\0';
        while (*cursor == ' ' || *cursor == '\t') cursor++;
        command = trim(cursor);
    }

    uint16_t modifiers = 0;
    char *save = NULL;
    char *part = strtok_r(combo, "+", &save);
    char *key_name = NULL;
    while (part) {
        if (!strcmp(part, "Mod4") || !strcmp(part, "Super")) modifiers |= XCB_MOD_MASK_4;
        else if (!strcmp(part, "Mod1") || !strcmp(part, "Alt")) modifiers |= XCB_MOD_MASK_1;
        else if (!strcmp(part, "Control") || !strcmp(part, "Ctrl")) modifiers |= XCB_MOD_MASK_CONTROL;
        else if (!strcmp(part, "Shift")) modifiers |= XCB_MOD_MASK_SHIFT;
        else key_name = part;
        part = strtok_r(NULL, "+", &save);
    }
    if (!key_name) return false;

    xcb_keysym_t sym = parse_keysym(key_name);
    if (sym == XCB_NO_SYMBOL) return false;

    Action action;
    if (!strcmp(action_text, "terminal")) action = ACTION_TERMINAL;
    else if (!strcmp(action_text, "close")) action = ACTION_CLOSE;
    else if (!strcmp(action_text, "kill")) action = ACTION_KILL;
    else if (!strcmp(action_text, "fullscreen")) action = ACTION_FULLSCREEN;
    else if (!strcmp(action_text, "focus_next")) action = ACTION_FOCUS_NEXT;
    else if (!strcmp(action_text, "exec")) {
        if (!command || !*command || strlen(command) >= MAX_KEYBIND_COMMAND)
            return false;
        action = ACTION_EXEC;
    } else {
        return false;
    }

    if (action != ACTION_EXEC && command && *command) return false;
    if (keybind_count >= MAX_KEYBINDS - MAX_DEFAULT_KEYBINDS) return false;

    memset(out, 0, sizeof(*out));
    out->keysym = sym;
    out->modifiers = modifiers;
    out->action = action;
    if (action == ACTION_EXEC)
        snprintf(out->command, sizeof(out->command), "%s", command);
    return true;
}

static void add_default_keybind(xcb_keysym_t sym, uint16_t modifiers, Action action) {
    if (keybind_count >= MAX_KEYBINDS) return;
    keybinds[keybind_count++] = (Keybind){
        .keysym = sym,
        .modifiers = modifiers,
        .action = action
    };
}

static void load_config(void) {
    const char *config_home = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    const char *suffix = "/marshmallowwm/marshmallowwm.conf";
    FILE *file = NULL;
    char *path = NULL;

    /* Try the explicitly configured XDG directory first. */
    if (config_home && *config_home) {
        size_t n = strlen(config_home) + strlen(suffix) + 1;
        path = malloc(n);
        if (path) {
            snprintf(path, n, "%s%s", config_home, suffix);
            file = fopen(path, "r");
            free(path);
            path = NULL;
        }
    }

    /* Then try the conventional per-user configuration directory. */
    if (!file && home && *home) {
        const char *home_suffix = "/.config/marshmallowwm/marshmallowwm.conf";
        size_t n = strlen(home) + strlen(home_suffix) + 1;
        path = malloc(n);
        if (path) {
            snprintf(path, n, "%s%s", home, home_suffix);
            file = fopen(path, "r");
            free(path);
            path = NULL;
        }
    }

    /* Finally, use the distribution-wide default configuration. */
    if (!file)
        file = fopen("/etc/xdg/marshmallowwm/marshmallowwm.conf", "r");

    if (!file) return;

    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, file) != -1) {
        char *p = trim(line);
        if (!*p || *p == '#') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq++ = '\0';
        char *key = trim(p);
        char *value = trim(eq);

        if (!strcmp(key, "border_width")) {
            char *end = NULL;
            unsigned long v = strtoul(value, &end, 10);
            if (end != value && !*end && v <= 32) config.border_width = (uint32_t)v;
        } else if (!strcmp(key, "focused_border")) {
            config.focused_border = parse_colour(value, config.focused_border);
        } else if (!strcmp(key, "unfocused_border")) {
            config.unfocused_border = parse_colour(value, config.unfocused_border);
        } else if (!strcmp(key, "center_new_windows")) {
            config.center_new_windows = !strcasecmp(value, "true") ||
                                       !strcmp(value, "1") ||
                                       !strcasecmp(value, "yes");
        } else if (!strcmp(key, "compositor")) {
            config.compositor = !strcasecmp(value, "true") ||
                                !strcmp(value, "1") ||
                                !strcasecmp(value, "yes");
        } else if (!strcmp(key, "modkey")) {
            if (!strcmp(value, "Mod1")) config.modkey = XCB_MOD_MASK_1;
            else if (!strcmp(value, "Mod4")) config.modkey = XCB_MOD_MASK_4;
            else if (!strcmp(value, "Control")) config.modkey = XCB_MOD_MASK_CONTROL;
        } else if (!strcmp(key, "terminal")) {
            if (*value) {
                snprintf(config.terminal, sizeof(config.terminal), "%s", value);
            }
        } else if (!strcmp(key, "autostart")) {
            if (*value && config.autostart_count < MAX_AUTOSTART) {
                snprintf(config.autostart[config.autostart_count],
                         sizeof(config.autostart[config.autostart_count]), "%s", value);
                config.autostart_count++;
            } else if (*value) {
                fprintf(stderr, "marshmallowwm: ignoring autostart command (limit reached): %s\n", value);
            }
        } else if (!strcmp(key, "keybind")) {
            Keybind binding;
            if (parse_keybind(value, &binding)) {
                keybinds[keybind_count++] = binding;
            } else {
                fprintf(stderr, "marshmallowwm: ignoring invalid keybind: %s\n", value);
            }
        }
    }
    free(line);
    fclose(file);
}

static xcb_atom_t intern_atom(const char *name) {
    xcb_intern_atom_cookie_t cookie =
        xcb_intern_atom(conn, 0, (uint16_t)strlen(name), name);
    xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(conn, cookie, NULL);
    if (!reply) return XCB_ATOM_NONE;
    xcb_atom_t atom = reply->atom;
    free(reply);
    return atom;
}

static void setup_atoms(void) {
#define ATOM(field, name) atoms.field = intern_atom(name)
    ATOM(wm_protocols, "WM_PROTOCOLS");
    ATOM(wm_delete_window, "WM_DELETE_WINDOW");
    ATOM(wm_state, "WM_STATE");
    ATOM(wm_s0, "WM_S0");
    ATOM(net_supported, "_NET_SUPPORTED");
    ATOM(net_supporting_wm_check, "_NET_SUPPORTING_WM_CHECK");
    ATOM(net_wm_name, "_NET_WM_NAME");
    ATOM(utf8_string, "UTF8_STRING");
    ATOM(net_client_list, "_NET_CLIENT_LIST");
    ATOM(net_active_window, "_NET_ACTIVE_WINDOW");
    ATOM(net_wm_state, "_NET_WM_STATE");
    ATOM(net_wm_state_fullscreen, "_NET_WM_STATE_FULLSCREEN");
    ATOM(net_number_of_desktops, "_NET_NUMBER_OF_DESKTOPS");
    ATOM(net_current_desktop, "_NET_CURRENT_DESKTOP");
    ATOM(net_wm_desktop, "_NET_WM_DESKTOP");
#undef ATOM
}

static Client *find_client(xcb_window_t window) {
    for (size_t i = 0; i < client_count; i++)
        if (clients[i].window == window) return &clients[i];
    return NULL;
}

static void update_client_list(void) {
    xcb_window_t windows[MAX_CLIENTS];
    for (size_t i = 0; i < client_count; i++) windows[i] = clients[i].window;
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, root, atoms.net_client_list,
                        XCB_ATOM_WINDOW, 32, (uint32_t)client_count, windows);
}

static void set_client_workspace_property(const Client *client) {
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, client->window,
                        atoms.net_wm_desktop, XCB_ATOM_CARDINAL, 32, 1,
                        &client->workspace);
}

static void update_current_workspace_property(void) {
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, root,
                        atoms.net_current_desktop, XCB_ATOM_CARDINAL, 32, 1,
                        &current_workspace);
}

static uint32_t requested_workspace(xcb_window_t window) {
    xcb_get_property_reply_t *reply = xcb_get_property_reply(
        conn, xcb_get_property(conn, 0, window, atoms.net_wm_desktop,
                               XCB_ATOM_CARDINAL, 0, 1), NULL);
    uint32_t workspace = current_workspace;
    if (reply && reply->format == 32 &&
        xcb_get_property_value_length(reply) >= (int)sizeof(uint32_t)) {
        uint32_t requested = *(uint32_t *)xcb_get_property_value(reply);
        if (requested < WORKSPACE_COUNT) workspace = requested;
    }
    free(reply);
    return workspace;
}

static void set_wm_state(xcb_window_t window, uint32_t state) {
    uint32_t data[2] = {state, XCB_WINDOW_NONE};
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, window, atoms.wm_state,
                        atoms.wm_state, 32, 2, data);
}

static void set_border(Client *client, bool is_focused) {
    uint32_t colour = is_focused ? config.focused_border : config.unfocused_border;
    xcb_change_window_attributes(conn, client->window, XCB_CW_BORDER_PIXEL, &colour);
}

static void focus_client(Client *client) {
    if (client && (client->hidden || client->workspace != current_workspace))
        return;
    if (!client) {
        focused = XCB_WINDOW_NONE;
        xcb_delete_property(conn, root, atoms.net_active_window);
        xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, root, XCB_CURRENT_TIME);
        xcb_flush(conn);
        return;
    }
    if (focused == client->window) return;
    Client *old = find_client(focused);
    if (old) set_border(old, false);
    focused = client->window;
    set_border(client, true);
    xcb_configure_window(conn, client->window, XCB_CONFIG_WINDOW_STACK_MODE,
                         (uint32_t[]){XCB_STACK_MODE_ABOVE});
    xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, client->window,
                        XCB_CURRENT_TIME);
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, root, atoms.net_active_window,
                        XCB_ATOM_WINDOW, 32, 1, &client->window);
    xcb_flush(conn);
}

static void focus_topmost_current_workspace(void) {
    for (size_t i = client_count; i > 0; i--) {
        Client *client = &clients[i - 1];
        if (client->workspace == current_workspace && !client->hidden) {
            focus_client(client);
            return;
        }
    }
    focus_client(NULL);
}

static void switch_workspace(uint32_t workspace) {
    if (workspace >= WORKSPACE_COUNT || workspace == current_workspace) return;

    Client *old_focus = find_client(focused);
    if (old_focus) set_border(old_focus, false);
    focus_client(NULL);

    current_workspace = workspace;
    for (size_t i = 0; i < client_count; i++) {
        Client *client = &clients[i];
        if (client->workspace == current_workspace) {
            if (client->hidden) {
                client->hidden = false;
                xcb_map_window(conn, client->window);
            }
        } else if (!client->hidden) {
            client->hidden = true;
            client->ignore_unmap++;
            xcb_unmap_window(conn, client->window);
        }
    }

    update_current_workspace_property();
    focus_topmost_current_workspace();
    xcb_flush(conn);
}

static void move_client_to_workspace(Client *client, uint32_t workspace) {
    if (!client || workspace >= WORKSPACE_COUNT || client->workspace == workspace)
        return;

    bool was_focused = focused == client->window;
    client->workspace = workspace;
    set_client_workspace_property(client);

    if (workspace == current_workspace) {
        if (client->hidden) {
            client->hidden = false;
            xcb_map_window(conn, client->window);
        }
        if (was_focused) focus_client(client);
    } else {
        if (!client->hidden) {
            client->hidden = true;
            client->ignore_unmap++;
            xcb_unmap_window(conn, client->window);
        }
        if (was_focused) {
            Client *old = find_client(focused);
            if (old) set_border(old, false);
            focus_client(NULL);
            focus_topmost_current_workspace();
        }
    }
    xcb_flush(conn);
}

static void configure_client(Client *client, int16_t x, int16_t y,
                             uint16_t width, uint16_t height) {
    uint32_t values[] = {(uint32_t)(int32_t)x, (uint32_t)(int32_t)y,
                         width ? width : 1, height ? height : 1};
    xcb_configure_window(conn, client->window,
                         XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                         XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
                         values);
}

static void manage_window(xcb_window_t window, bool map) {
    if (find_client(window) || client_count >= MAX_CLIENTS || window == root) return;

    xcb_get_window_attributes_cookie_t ac = xcb_get_window_attributes(conn, window);
    xcb_get_window_attributes_reply_t *attr =
        xcb_get_window_attributes_reply(conn, ac, NULL);
    if (!attr || attr->override_redirect) {
        free(attr);
        if (map) xcb_map_window(conn, window);
        return;
    }
    free(attr);

    xcb_get_geometry_cookie_t gc = xcb_get_geometry(conn, window);
    xcb_get_geometry_reply_t *geo = xcb_get_geometry_reply(conn, gc, NULL);
    if (!geo) return;

    Client *client = &clients[client_count++];
    memset(client, 0, sizeof(*client));
    client->window = window;
    client->workspace = requested_workspace(window);
    client->hidden = client->workspace != current_workspace;

    int16_t x = geo->x, y = geo->y;
    uint16_t width = geo->width, height = geo->height;
    if (config.center_new_windows && (x == 0 && y == 0)) {
        x = (int16_t)((screen->width_in_pixels - width) / 2);
        y = (int16_t)((screen->height_in_pixels - height) / 2);
    }
    free(geo);

    uint32_t border = config.border_width;
    xcb_configure_window(conn, window, XCB_CONFIG_WINDOW_BORDER_WIDTH, &border);
    xcb_change_window_attributes(conn, window, XCB_CW_BORDER_PIXEL,
                                 &config.unfocused_border);
    configure_client(client, x, y, width, height);

    /*
     * One passive grab handles both click-to-focus and Super-drag.
     * The pointer is held briefly on button press; handle_button() either
     * replays an ordinary click to the application or releases the pointer
     * for a WM move/resize operation. Keeping this as a single grab avoids
     * overlapping AnyModifier and modifier-specific grabs.
     */
    xcb_grab_button(conn, 0, window,
                    XCB_EVENT_MASK_BUTTON_PRESS |
                    XCB_EVENT_MASK_BUTTON_RELEASE |
                    XCB_EVENT_MASK_POINTER_MOTION,
                    XCB_GRAB_MODE_SYNC, XCB_GRAB_MODE_ASYNC,
                    XCB_WINDOW_NONE, XCB_CURSOR_NONE,
                    XCB_BUTTON_INDEX_ANY, XCB_MOD_MASK_ANY);

    set_wm_state(window, 1); /* NormalState */
    set_client_workspace_property(client);
    if (map && !client->hidden) xcb_map_window(conn, window);
    if (!map && client->hidden) {
        client->ignore_unmap++;
        xcb_unmap_window(conn, window);
    }
    update_client_list();
    if (!client->hidden) focus_client(client);
}

static void unmanage_window(xcb_window_t window) {
    for (size_t i = 0; i < client_count; i++) {
        if (clients[i].window != window) continue;
        bool was_focused = focused == window;
        memmove(&clients[i], &clients[i + 1],
                (client_count - i - 1) * sizeof(Client));
        client_count--;
        if (was_focused) {
            focused = XCB_WINDOW_NONE;
            focus_topmost_current_workspace();
        }
        update_client_list();
        return;
    }
}

static bool client_supports_delete(xcb_window_t window) {
    xcb_get_property_cookie_t cookie =
        xcb_get_property(conn, 0, window, atoms.wm_protocols, XCB_ATOM_ATOM,
                         0, 64);
    xcb_get_property_reply_t *reply = xcb_get_property_reply(conn, cookie, NULL);
    if (!reply) return false;
    bool found = false;
    xcb_atom_t *values = xcb_get_property_value(reply);
    int count = xcb_get_property_value_length(reply) / (int)sizeof(xcb_atom_t);
    for (int i = 0; i < count; i++)
        if (values[i] == atoms.wm_delete_window) found = true;
    free(reply);
    return found;
}

static void close_focused(void) {
    if (focused == XCB_WINDOW_NONE) return;
    if (client_supports_delete(focused)) {
        xcb_client_message_event_t event = {0};
        event.response_type = XCB_CLIENT_MESSAGE;
        event.format = 32;
        event.window = focused;
        event.type = atoms.wm_protocols;
        event.data.data32[0] = atoms.wm_delete_window;
        event.data.data32[1] = XCB_CURRENT_TIME;
        xcb_send_event(conn, 0, focused, XCB_EVENT_MASK_NO_EVENT,
                       (const char *)&event);
    } else {
        xcb_kill_client(conn, focused);
    }
}

static void toggle_fullscreen(Client *client) {
    if (!client) return;
    uint32_t values[4];
    if (!client->fullscreen) {
        xcb_get_geometry_reply_t *geo =
            xcb_get_geometry_reply(conn, xcb_get_geometry(conn, client->window), NULL);
        if (!geo) return;
        client->old_x = geo->x; client->old_y = geo->y;
        client->old_width = geo->width; client->old_height = geo->height;
        client->old_border = geo->border_width;
        free(geo);
        client->fullscreen = true;
        values[0] = 0; values[1] = 0;
        values[2] = screen->width_in_pixels; values[3] = screen->height_in_pixels;
    } else {
        client->fullscreen = false;
        values[0] = (uint32_t)(int32_t)client->old_x;
        values[1] = (uint32_t)(int32_t)client->old_y;
        values[2] = client->old_width; values[3] = client->old_height;
    }
    xcb_configure_window(conn, client->window,
                         XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                         XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
                         values);
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, client->window,
                        atoms.net_wm_state, XCB_ATOM_ATOM, 32,
                        client->fullscreen ? 1 : 0,
                        client->fullscreen ? &atoms.net_wm_state_fullscreen : NULL);
}

static void focus_next(void) {
    if (!client_count) return;
    size_t start = 0;
    for (size_t i = 0; i < client_count; i++) {
        if (clients[i].window == focused) {
            start = (i + 1) % client_count;
            break;
        }
    }
    for (size_t step = 0; step < client_count; step++) {
        size_t index = (start + step) % client_count;
        if (clients[index].workspace == current_workspace && !clients[index].hidden) {
            focus_client(&clients[index]);
            return;
        }
    }
}

static void spawn_terminal(void) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("marshmallowwm: could not fork terminal");
        return;
    }
    if (pid == 0) {
        setsid();
        execlp(config.terminal, config.terminal, (char *)NULL);
        perror("marshmallowwm: could not start terminal");
        _exit(EXIT_FAILURE);
    }
}

static void spawn_command(const char *command) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("marshmallowwm: could not fork command");
        return;
    }
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        perror("marshmallowwm: could not execute command");
        _exit(EXIT_FAILURE);
    }
}

static void run_autostart(void) {
    for (size_t i = 0; i < config.autostart_count; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("marshmallowwm: could not fork autostart command");
            continue;
        }
        if (pid == 0) {
            setsid();
            execl("/bin/sh", "sh", "-c", config.autostart[i], (char *)NULL);
            perror("marshmallowwm: could not execute autostart command");
            _exit(EXIT_FAILURE);
        }
    }
}

static void grab_key(xcb_keysym_t sym, uint16_t modifiers) {
    xcb_keycode_t *codes = xcb_key_symbols_get_keycode(keysyms, sym);
    if (!codes) return;

    /* Also grab with CapsLock and NumLock enabled. */
    const uint16_t lock_masks[] = {
        0,
        XCB_MOD_MASK_LOCK,
        XCB_MOD_MASK_2,
        XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2
    };
    for (xcb_keycode_t *code = codes; *code != XCB_NO_SYMBOL; code++) {
        for (size_t i = 0; i < sizeof(lock_masks) / sizeof(lock_masks[0]); i++) {
            xcb_grab_key(conn, 0, root, modifiers | lock_masks[i], *code,
                         XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
        }
    }
    free(codes);
}

static void grab_keys(void) {
    /* Keep the built-in shortcuts available alongside user-defined bindings.
       Custom bindings are stored first, so they take priority on conflicts. */
    add_default_keybind(XK_Return, config.modkey, ACTION_TERMINAL);
    add_default_keybind(XK_Tab, config.modkey, ACTION_FOCUS_NEXT);
    add_default_keybind(XK_q, config.modkey, ACTION_CLOSE);
    add_default_keybind(XK_F4, config.modkey, ACTION_CLOSE);
    add_default_keybind(XK_F11, config.modkey, ACTION_FULLSCREEN);
    add_default_keybind(XK_q, config.modkey | XCB_MOD_MASK_SHIFT, ACTION_KILL);
    for (uint32_t i = 0; i < WORKSPACE_COUNT; i++) {
        if (keybind_count >= MAX_KEYBINDS) break;
        keybinds[keybind_count++] = (Keybind){
            .keysym = (xcb_keysym_t)(XK_1 + i),
            .modifiers = config.modkey,
            .action = ACTION_SWITCH_WORKSPACE,
            .workspace = i
        };
    }

    for (size_t i = 0; i < keybind_count; i++)
        grab_key(keybinds[i].keysym, keybinds[i].modifiers);
}

static void setup_ewmh(void) {
    xcb_window_t check = xcb_generate_id(conn);
    xcb_create_window(conn, XCB_COPY_FROM_PARENT, check, root, -1, -1, 1, 1,
                      0, XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, 0, NULL);
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, root,
                        atoms.net_supporting_wm_check, XCB_ATOM_WINDOW, 32, 1, &check);
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, check,
                        atoms.net_supporting_wm_check, XCB_ATOM_WINDOW, 32, 1, &check);
    const char name[] = "marshmallowWM";
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, check, atoms.net_wm_name,
                        atoms.utf8_string, 8, (uint32_t)(sizeof(name) - 1), name);
    xcb_atom_t supported[] = {atoms.net_supported, atoms.net_supporting_wm_check,
        atoms.net_wm_name, atoms.net_client_list, atoms.net_active_window,
        atoms.net_wm_state, atoms.net_wm_state_fullscreen,
        atoms.net_number_of_desktops, atoms.net_current_desktop, atoms.net_wm_desktop};
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, root, atoms.net_supported,
                        XCB_ATOM_ATOM, 32,
                        (uint32_t)(sizeof(supported) / sizeof(supported[0]) - 1),
                        &supported[1]);
    uint32_t desktop_count = WORKSPACE_COUNT;
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, root,
                        atoms.net_number_of_desktops, XCB_ATOM_CARDINAL, 32, 1,
                        &desktop_count);
    update_current_workspace_property();
}

static void handle_key(xcb_key_press_event_t *event) {
    uint16_t state = event->state & (uint16_t)~(XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2);
    xcb_keysym_t sym = xcb_key_symbols_get_keysym(keysyms, event->detail, 0);

    for (size_t i = 0; i < keybind_count; i++) {
        Keybind *binding = &keybinds[i];
        if (state != binding->modifiers || sym != binding->keysym) continue;

        switch (binding->action) {
        case ACTION_TERMINAL:
            spawn_terminal();
            break;
        case ACTION_CLOSE:
            close_focused();
            break;
        case ACTION_KILL:
            if (focused != XCB_WINDOW_NONE) xcb_kill_client(conn, focused);
            break;
        case ACTION_FULLSCREEN:
            toggle_fullscreen(find_client(focused));
            break;
        case ACTION_FOCUS_NEXT:
            focus_next();
            break;
        case ACTION_EXEC:
            spawn_command(binding->command);
            break;
        case ACTION_SWITCH_WORKSPACE:
            switch_workspace(binding->workspace);
            break;
        }
        break;
    }
}

static void handle_button(xcb_button_press_event_t *event) {
    /* The passive grab reports the grabbed client in event->event. */
    Client *client = find_client(event->event);
    if (!client) client = find_client(event->child);
    if (!client) {
        xcb_allow_events(conn, XCB_ALLOW_REPLAY_POINTER, event->time);
        return;
    }

    focus_client(client);

    uint16_t state = event->state & (uint16_t)~(XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2);
    bool has_modkey = (state & config.modkey) == config.modkey;
    bool drag_button = event->detail == XCB_BUTTON_INDEX_1 ||
                       event->detail == XCB_BUTTON_INDEX_3;

    if (has_modkey && drag_button) {
        moving_window = client->window;
        resizing = event->detail == XCB_BUTTON_INDEX_3;
        drag_x = event->root_x;
        drag_y = event->root_y;

        xcb_get_geometry_reply_t *geo =
            xcb_get_geometry_reply(conn, xcb_get_geometry(conn, client->window), NULL);
        if (geo) {
            win_x = geo->x;
            win_y = geo->y;
            win_width = geo->width;
            win_height = geo->height;
            free(geo);
            /* Continue delivering motion and release events to marshmallowWM. */
            xcb_allow_events(conn, XCB_ALLOW_ASYNC_POINTER, event->time);
        } else {
            moving_window = XCB_WINDOW_NONE;
            xcb_allow_events(conn, XCB_ALLOW_REPLAY_POINTER, event->time);
        }
    } else {
        /* Focus first, then pass the exact click through to the application. */
        moving_window = XCB_WINDOW_NONE;
        xcb_allow_events(conn, XCB_ALLOW_REPLAY_POINTER, event->time);
    }
    xcb_flush(conn);
}

static void handle_motion(xcb_motion_notify_event_t *event) {
    if (moving_window == XCB_WINDOW_NONE) return;
    int dx = event->root_x - drag_x;
    int dy = event->root_y - drag_y;
    if (resizing) {
        int w = (int)win_width + dx, h = (int)win_height + dy;
        configure_client(find_client(moving_window), win_x, win_y,
                         (uint16_t)(w < 80 ? 80 : w),
                         (uint16_t)(h < 60 ? 60 : h));
    } else {
        configure_client(find_client(moving_window),
                         (int16_t)(win_x + dx), (int16_t)(win_y + dy),
                         win_width, win_height);
    }
}

static void handle_configure_request(xcb_configure_request_event_t *event) {
    Client *client = find_client(event->window);
    if (!client) {
        /*
         * XCB expects values packed in the order of the bits set in
         * value_mask. A ConfigureRequest often contains only WIDTH and
         * HEIGHT, so using fixed array positions here makes XCB read the
         * wrong values and can reduce new windows to 1x1.
         */
        uint32_t values[7];
        uint16_t mask = event->value_mask;
        int i = 0;

        if (mask & XCB_CONFIG_WINDOW_X)
            values[i++] = (uint32_t)(int32_t)event->x;
        if (mask & XCB_CONFIG_WINDOW_Y)
            values[i++] = (uint32_t)(int32_t)event->y;
        if (mask & XCB_CONFIG_WINDOW_WIDTH)
            values[i++] = event->width;
        if (mask & XCB_CONFIG_WINDOW_HEIGHT)
            values[i++] = event->height;
        if (mask & XCB_CONFIG_WINDOW_BORDER_WIDTH)
            values[i++] = event->border_width;
        if (mask & XCB_CONFIG_WINDOW_SIBLING)
            values[i++] = event->sibling;
        if (mask & XCB_CONFIG_WINDOW_STACK_MODE)
            values[i++] = event->stack_mode;

        if (mask)
            xcb_configure_window(conn, event->window, mask, values);
        return;
    }
    uint32_t values[7];
    uint16_t mask = event->value_mask;
    int i = 0;
    if (mask & XCB_CONFIG_WINDOW_X) values[i++] = (uint32_t)(int32_t)event->x;
    if (mask & XCB_CONFIG_WINDOW_Y) values[i++] = (uint32_t)(int32_t)event->y;
    if (mask & XCB_CONFIG_WINDOW_WIDTH) values[i++] = event->width;
    if (mask & XCB_CONFIG_WINDOW_HEIGHT) values[i++] = event->height;
    if (mask & XCB_CONFIG_WINDOW_BORDER_WIDTH) values[i++] = event->border_width;
    if (mask & XCB_CONFIG_WINDOW_SIBLING) values[i++] = event->sibling;
    if (mask & XCB_CONFIG_WINDOW_STACK_MODE) values[i++] = event->stack_mode;
    if (mask) xcb_configure_window(conn, event->window, mask, values);
}

static void scan_existing_windows(void) {
    xcb_query_tree_reply_t *tree =
        xcb_query_tree_reply(conn, xcb_query_tree(conn, root), NULL);
    if (!tree) return;
    int len = xcb_query_tree_children_length(tree);
    xcb_window_t *children = xcb_query_tree_children(tree);
    for (int i = 0; i < len; i++) {
        xcb_get_window_attributes_reply_t *attr =
            xcb_get_window_attributes_reply(conn,
                xcb_get_window_attributes(conn, children[i]), NULL);
        if (attr && attr->map_state == XCB_MAP_STATE_VIEWABLE)
            manage_window(children[i], false);
        free(attr);
    }
    free(tree);
}

static void claim_wm_selection(void) {
    xcb_window_t owner = xcb_generate_id(conn);
    xcb_create_window(conn, XCB_COPY_FROM_PARENT, owner, root, -1, -1, 1, 1,
                      0, XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, 0, NULL);
    xcb_set_selection_owner(conn, owner, atoms.wm_s0, XCB_CURRENT_TIME);
    xcb_get_selection_owner_reply_t *reply =
        xcb_get_selection_owner_reply(conn,
            xcb_get_selection_owner(conn, atoms.wm_s0), NULL);
    if (!reply || reply->owner != owner) die("another window manager owns WM_S0");
    free(reply);
}

int main(void) {
    signal(SIGCHLD, SIG_IGN);
    load_config();
    int screen_number = 0;
    conn = xcb_connect(NULL, &screen_number);
    if (xcb_connection_has_error(conn)) die("cannot connect to X server");

    const xcb_setup_t *setup = xcb_get_setup(conn);
    xcb_screen_iterator_t iter = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screen_number; i++) xcb_screen_next(&iter);
    screen = iter.data;
    root = screen->root;

    /* Start with a plain black root background. */
    uint32_t background = 0x000000;
    xcb_change_window_attributes(conn, root, XCB_CW_BACK_PIXEL, &background);
    xcb_clear_area(conn, 0, root, 0, 0, 0, 0);
    xcb_flush(conn);

    setup_atoms();
    claim_wm_selection();

    uint32_t event_mask = XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
        XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_BUTTON_PRESS |
        XCB_EVENT_MASK_ENTER_WINDOW | XCB_EVENT_MASK_STRUCTURE_NOTIFY;
    xcb_void_cookie_t select_cookie =
        xcb_change_window_attributes_checked(conn, root, XCB_CW_EVENT_MASK, &event_mask);
    xcb_generic_error_t *error = xcb_request_check(conn, select_cookie);
    if (error) {
        free(error);
        die("could not select SubstructureRedirect; another WM may be running");
    }

    keysyms = xcb_key_symbols_alloc(conn);
    if (!keysyms) die("could not initialise X keyboard symbols");
    grab_keys();
    setup_ewmh();
    scan_existing_windows();

    /* Gelatin is layered onto the known-working WM without changing its
       pointer grabs, click replay, drag handling, or key handling. */
    if (config.compositor)
        (void)gelatin_init(conn, screen);

    xcb_flush(conn);

    fprintf(stderr, "marshmallowwm: running on display %s\n", getenv("DISPLAY") ?
            getenv("DISPLAY") : "(default)");

    run_autostart();

    while (running) {
        xcb_generic_event_t *event = xcb_wait_for_event(conn);
        if (!event) break;
        if (gelatin_handle_event(event)) {
            free(event);
            xcb_flush(conn);
            continue;
        }
        switch (event->response_type & (uint8_t)~0x80) {
        case XCB_MAP_REQUEST: {
            xcb_map_request_event_t *e = (xcb_map_request_event_t *)event;
            manage_window(e->window, true);
            break;
        }
        case XCB_CONFIGURE_REQUEST:
            handle_configure_request((xcb_configure_request_event_t *)event);
            break;
        case XCB_DESTROY_NOTIFY:
            unmanage_window(((xcb_destroy_notify_event_t *)event)->window);
            break;
        case XCB_UNMAP_NOTIFY: {
            xcb_window_t window = ((xcb_unmap_notify_event_t *)event)->window;
            Client *client = find_client(window);
            if (client && client->ignore_unmap > 0)
                client->ignore_unmap--;
            else
                unmanage_window(window);
            break;
        }
        case XCB_BUTTON_PRESS:
            handle_button((xcb_button_press_event_t *)event);
            break;
        case XCB_MOTION_NOTIFY:
            handle_motion((xcb_motion_notify_event_t *)event);
            break;
        case XCB_BUTTON_RELEASE:
            if (moving_window != XCB_WINDOW_NONE) {
                moving_window = XCB_WINDOW_NONE;
                xcb_ungrab_pointer(conn, XCB_CURRENT_TIME);
            }
            break;
        case XCB_KEY_PRESS:
            handle_key((xcb_key_press_event_t *)event);
            break;
        case XCB_ENTER_NOTIFY: {
            xcb_enter_notify_event_t *e = (xcb_enter_notify_event_t *)event;
            Client *client = find_client(e->event);
            if (client && e->mode == XCB_NOTIFY_MODE_NORMAL) focus_client(client);
            break;
        }
        case XCB_CLIENT_MESSAGE: {
            xcb_client_message_event_t *e = (xcb_client_message_event_t *)event;
            if (e->type == atoms.net_wm_state &&
                (e->data.data32[1] == atoms.net_wm_state_fullscreen ||
                 e->data.data32[2] == atoms.net_wm_state_fullscreen)) {
                Client *client = find_client(e->window);
                if (client && e->data.data32[0] != 0)
                    toggle_fullscreen(client);
            } else if (e->type == atoms.net_current_desktop) {
                switch_workspace(e->data.data32[0]);
            } else if (e->type == atoms.net_wm_desktop) {
                Client *client = find_client(e->window);
                move_client_to_workspace(client, e->data.data32[0]);
            }
            break;
        }
        default:
            break;
        }
        free(event);
        gelatin_repaint();
        xcb_flush(conn);
    }

    gelatin_shutdown();
    xcb_key_symbols_free(keysyms);
    xcb_disconnect(conn);
    return EXIT_SUCCESS;
}
