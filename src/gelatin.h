#ifndef MARSHMALLOW_GELATIN_H
#define MARSHMALLOW_GELATIN_H

#include <stdbool.h>
#include <xcb/xcb.h>

/* Gelatin is an optional, in-process X11 compositor. */
bool gelatin_init(xcb_connection_t *connection, xcb_screen_t *screen);
bool gelatin_handle_event(xcb_generic_event_t *event);
void gelatin_repaint(void);
void gelatin_shutdown(void);

#endif
