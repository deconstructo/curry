/* gpio_line.h — one requested GPIO line, over libgpiod 1.x or 2.x.
 *
 * libgpiod 2 replaced the whole 1.x interface, and distributions supply one or the
 * other, so the version is chosen when curry is compiled: 1.x defines the macro
 * GPIOD_LINE_BULK_MAX_LINES, 2.x has no such macro. Everything that names a gpiod type
 * is in this file. Included only by rpi.c.
 *
 * Failing functions return NULL or -1 and set errno. */

#ifndef CURRY_RPI_GPIO_LINE_H
#define CURRY_RPI_GPIO_LINE_H

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <gpiod.h>

typedef enum { GPIO_INPUT, GPIO_OUTPUT, GPIO_RISING, GPIO_FALLING, GPIO_BOTH } GpioMode;

/* Who uses a line's events: a waiting gpio-wait-edge or a watcher. Two readers would
 * take each other's events and one would block in read(), and a line in use must not be
 * freed (#910). Changed only by gpio_claim and gpio_unclaim in rpi.c, under a lock. */
typedef enum { GPIO_IDLE, GPIO_WAITING, GPIO_WATCHED, GPIO_CLOSED } GpioState;

#ifdef GPIOD_LINE_BULK_MAX_LINES   /* ---- libgpiod 1.x ---- */

typedef struct {
    struct gpiod_chip *chip;
    struct gpiod_line *line;
    GpioMode           mode;
    GpioState          state;
} GpioLine;

static void gpio_line_free(GpioLine *g) {
    int e = errno;
    if (g->line) gpiod_line_release(g->line);
    if (g->chip) gpiod_chip_close(g->chip);
    free(g);
    errno = e;
}

static GpioLine *gpio_line_open(const char *chip_path, unsigned offset, GpioMode mode) {
    GpioLine *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->mode = mode;
    int rc = -1;
    if ((g->chip = gpiod_chip_open(chip_path)) != NULL) {
        struct gpiod_line *line = gpiod_chip_get_line(g->chip, offset);
        if (line) {
            switch (mode) {
                case GPIO_INPUT:   rc = gpiod_line_request_input(line, "curry"); break;
                case GPIO_OUTPUT:  rc = gpiod_line_request_output(line, "curry", 0); break;
                case GPIO_RISING:  rc = gpiod_line_request_rising_edge_events(line, "curry"); break;
                case GPIO_FALLING: rc = gpiod_line_request_falling_edge_events(line, "curry"); break;
                case GPIO_BOTH:    rc = gpiod_line_request_both_edges_events(line, "curry"); break;
            }
            if (rc == 0) g->line = line;
        }
    }
    if (rc < 0) { gpio_line_free(g); return NULL; }
    return g;
}

static int gpio_line_get(GpioLine *g) { return gpiod_line_get_value(g->line); }
static int gpio_line_set(GpioLine *g, int on) { return gpiod_line_set_value(g->line, on); }
static int gpio_line_fd(GpioLine *g) { return gpiod_line_event_get_fd(g->line); }

static int gpio_line_read_edge(GpioLine *g, int *rising, int64_t *ts_ns) {
    struct gpiod_line_event ev;
    if (gpiod_line_event_read(g->line, &ev) < 0) return -1;
    *rising = ev.event_type == GPIOD_LINE_EVENT_RISING_EDGE;
    *ts_ns  = (int64_t)ev.ts.tv_sec * 1000000000LL + ev.ts.tv_nsec;
    return 0;
}

#else   /* ---- libgpiod 2.x ---- */

typedef struct {
    struct gpiod_line_request      *req;
    struct gpiod_edge_event_buffer *events;   /* room for one; edge modes only */
    unsigned                        offset;
    GpioMode                        mode;
    GpioState                       state;
} GpioLine;

static void gpio_line_free(GpioLine *g) {
    int e = errno;
    if (g->events) gpiod_edge_event_buffer_free(g->events);
    if (g->req)    gpiod_line_request_release(g->req);
    free(g);
    errno = e;
}

static GpioLine *gpio_line_open(const char *chip_path, unsigned offset, GpioMode mode) {
    GpioLine *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->mode   = mode;
    g->offset = offset;

    struct gpiod_chip           *chip = gpiod_chip_open(chip_path);
    struct gpiod_line_settings  *ls = NULL;
    struct gpiod_line_config    *lc = NULL;
    struct gpiod_request_config *rc = NULL;
    if (chip && (ls = gpiod_line_settings_new()) && (lc = gpiod_line_config_new()) &&
        (rc = gpiod_request_config_new())) {
        gpiod_request_config_set_consumer(rc, "curry");
        int bad;
        if (mode == GPIO_OUTPUT) {
            bad = gpiod_line_settings_set_direction(ls, GPIOD_LINE_DIRECTION_OUTPUT) < 0 ||
                  gpiod_line_settings_set_output_value(ls, GPIOD_LINE_VALUE_INACTIVE) < 0;
        } else {
            bad = gpiod_line_settings_set_direction(ls, GPIOD_LINE_DIRECTION_INPUT) < 0 ||
                  gpiod_line_settings_set_edge_detection(ls,
                      mode == GPIO_RISING  ? GPIOD_LINE_EDGE_RISING  :
                      mode == GPIO_FALLING ? GPIOD_LINE_EDGE_FALLING :
                      mode == GPIO_BOTH    ? GPIOD_LINE_EDGE_BOTH    : GPIOD_LINE_EDGE_NONE) < 0;
        }
        if (!bad && gpiod_line_config_add_line_settings(lc, &offset, 1, ls) == 0 &&
            (mode == GPIO_INPUT || mode == GPIO_OUTPUT || (g->events = gpiod_edge_event_buffer_new(1))))
            g->req = gpiod_chip_request_lines(chip, rc, lc);
    }
    int e = errno;
    if (rc)   gpiod_request_config_free(rc);
    if (lc)   gpiod_line_config_free(lc);
    if (ls)   gpiod_line_settings_free(ls);
    if (chip) gpiod_chip_close(chip);   /* the request does not need it */
    errno = e;
    if (!g->req) { gpio_line_free(g); return NULL; }
    return g;
}

static int gpio_line_get(GpioLine *g) {
    enum gpiod_line_value v = gpiod_line_request_get_value(g->req, g->offset);
    return v == GPIOD_LINE_VALUE_ERROR ? -1 : v == GPIOD_LINE_VALUE_ACTIVE;
}
static int gpio_line_set(GpioLine *g, int on) {
    return gpiod_line_request_set_value(g->req, g->offset, on ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE);
}
static int gpio_line_fd(GpioLine *g) { return gpiod_line_request_get_fd(g->req); }

static int gpio_line_read_edge(GpioLine *g, int *rising, int64_t *ts_ns) {
    int n = gpiod_line_request_read_edge_events(g->req, g->events, 1);
    if (n < 0) return -1;
    struct gpiod_edge_event *ev = n > 0 ? gpiod_edge_event_buffer_get_event(g->events, 0) : NULL;
    if (!ev) { errno = EIO; return -1; }
    *rising = gpiod_edge_event_get_event_type(ev) == GPIOD_EDGE_EVENT_RISING_EDGE;
    *ts_ns  = (int64_t)gpiod_edge_event_get_timestamp_ns(ev);
    return 0;
}

#endif

static int gpio_line_has_edges(const GpioLine *g) { return g->mode >= GPIO_RISING; }

#endif
