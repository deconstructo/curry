/* PLplot module for Curry Scheme.
 * Ported from siod-tr/siod_plplot.c (SIOD-TR project).
 * Requires: libplplot-dev  (sudo apt install libplplot-dev)
 */

#include <curry.h>
#include <curry_checked_args.h>
#include <plplot/plplot.h>
#include <stdlib.h>
#include <string.h>

/* ---- Array conversion helpers ----
 *
 * The arrays are the collector's (gc.h), not malloc'd: PLplot draws at once
 * and keeps no pointer to them, and an error raised part way (a bad element,
 * or a bad argument converted after an earlier list) leaks nothing. With
 * malloc, every array made before the error leaked. */

#include "gc.h"      /* gc_alloc_atomic, gc_alloc */
#include "numeric.h" /* num_is_real */

/* Any real number: fixnum, flonum, bignum, exact rational. A bignum or a
 * rational used to be read by curry_float as if it were a flonum (garbage);
 * since #762 that raises, so convert it instead. */
static PLFLT plflt_of(curry_val v) {
    if (curry_is_fixnum(v)) return (PLFLT)curry_fixnum(v);
    if (curry_is_float(v))  return (PLFLT)curry_float(v);
    if (num_is_real(v))   return (PLFLT)curry_number_to_double(v);
    curry_error("plplot: expected a list of real numbers");
}

/* #892: every list is counted with curry_list_length (a circular list hung
 * the plain loop), and each second walk stops at that count. */
static int plot_list_length(curry_val lst) {
    int n = curry_list_length(lst);
    if (n < 0) curry_error("plplot: expected a proper list of real numbers");
    return n;
}

static PLFLT *list_to_plflt(curry_val lst, int *out_n) {
    int n = plot_list_length(lst);
    *out_n = n;
    if (n == 0) return NULL;
    PLFLT *arr = gc_alloc_atomic((size_t)n * sizeof(PLFLT));
    int i = 0;
    for (curry_val p = lst; curry_is_pair(p) && i < n; p = curry_cdr(p), i++)
        arr[i] = plflt_of(curry_car(p));
    if (i < n) curry_error("plplot: the list changed while it was read");
    return arr;
}

/* Every row must have as many numbers as the first. Each row's array was
 * sized from the first row's length, and a longer later row was written past
 * its end (a heap overflow); a shorter one left numbers unset. */
static PLFLT **list_to_plflt2d(curry_val lst, int *out_nx, int *out_ny) {
    int ny = plot_list_length(lst);
    if (ny == 0) { *out_nx = *out_ny = 0; return NULL; }
    int nx = plot_list_length(curry_car(lst));
    PLFLT **arr = gc_alloc_scratch((size_t)ny * sizeof(PLFLT *));
    int i = 0;
    for (curry_val row = lst; curry_is_pair(row) && i < ny; row = curry_cdr(row), i++) {
        int len = plot_list_length(curry_car(row));
        if (len != nx) curry_error("plplot: every row of z must have the same length");
        arr[i] = gc_alloc_atomic((size_t)(nx > 0 ? nx : 1) * sizeof(PLFLT));
        int j = 0;
        for (curry_val p = curry_car(row); curry_is_pair(p) && j < nx; p = curry_cdr(p), j++)
            arr[i][j] = plflt_of(curry_car(p));
        if (j < nx) curry_error("plplot: the list changed while it was read");
    }
    if (i < ny) curry_error("plplot: the list changed while it was read");
    *out_nx = nx; *out_ny = ny;
    return arr;
}

static double to_double(curry_val v, const char *ctx) {
    if (curry_is_fixnum(v)) return (double)curry_fixnum(v);
    if (curry_is_float(v))  return curry_float(v);
    if (num_is_real(v))   return curry_number_to_double(v);
    curry_error("%s: expected a real number", ctx);
}

/* ---- Setup / teardown ---- */

static curry_val fn_plot_init(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    plspause(0);  /* never pause for user interaction — this is a batch API */
    plinit();
    return curry_void();
}
static curry_val fn_plot_end(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud; plend(); return curry_void();
}
static curry_val fn_plot_device(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    if (!curry_is_string(av[0])) curry_error("plot-device: expected string");
    plsdev(checked_string(av[0], 1, "plot-device")); return curry_void();
}
static curry_val fn_plot_output(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    if (!curry_is_string(av[0])) curry_error("plot-output: expected string");
    plsfnam(checked_string(av[0], 1, "plot-output")); return curry_void();
}
static curry_val fn_plot_font_size(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; plschr(0.0, (PLFLT)to_double(av[0], "plot-font-size")); return curry_void();
}

/* ---- Environment ---- */

static curry_val fn_plot_env(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    plenv((PLFLT)to_double(av[0],"plot-env"), (PLFLT)to_double(av[1],"plot-env"),
          (PLFLT)to_double(av[2],"plot-env"), (PLFLT)to_double(av[3],"plot-env"), 0, 0);
    return curry_void();
}
static curry_val fn_plot_env_log(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    plenv((PLFLT)to_double(av[0],"plot-env-log"), (PLFLT)to_double(av[1],"plot-env-log"),
          (PLFLT)to_double(av[2],"plot-env-log"), (PLFLT)to_double(av[3],"plot-env-log"),
          0, (PLINT)to_double(av[4],"plot-env-log"));
    return curry_void();
}
static curry_val fn_plot_labels(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    if (!curry_is_string(av[0]) || !curry_is_string(av[1]) || !curry_is_string(av[2]))
        curry_error("plot-labels: expected 3 strings");
    pllab(checked_string(av[0], 1, "plot-labels"), checked_string(av[1], 2, "plot-labels"), checked_string(av[2], 3, "plot-labels"));
    return curry_void();
}
static curry_val fn_plot_box(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    if (!curry_is_string(av[0]) || !curry_is_string(av[1]))
        curry_error("plot-box: expected 2 strings");
    plbox(checked_string(av[0], 1, "plot-box"), 0.0, 0, checked_string(av[1], 2, "plot-box"), 0.0, 0);
    return curry_void();
}

/* ---- Color / style ---- */

static curry_val fn_plot_color(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; plcol0((PLINT)to_double(av[0],"plot-color")); return curry_void();
}
static curry_val fn_plot_color_rgb(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    plscol0(15, (PLINT)to_double(av[0],"plot-color-rgb"),
                (PLINT)to_double(av[1],"plot-color-rgb"),
                (PLINT)to_double(av[2],"plot-color-rgb"));
    plcol0(15); return curry_void();
}
static curry_val fn_plot_width(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud; plwidth((PLFLT)to_double(av[0],"plot-width")); return curry_void();
}
static curry_val fn_plot_bg_color(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    plscolbg((PLINT)to_double(av[0],"plot-background-color"),
             (PLINT)to_double(av[1],"plot-background-color"),
             (PLINT)to_double(av[2],"plot-background-color"));
    return curry_void();
}

/* ---- 2D plotting ---- */

static curry_val fn_plot_line(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int nx, ny;
    PLFLT *x = list_to_plflt(av[0], &nx);
    PLFLT *y = list_to_plflt(av[1], &ny);
    if (!x || !y || nx != ny) { curry_error("plot-line: x and y must be equal-length number lists"); }
    plline(nx, x, y); return curry_void();
}
static curry_val fn_plot_points(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int nx, ny;
    PLFLT *x = list_to_plflt(av[0], &nx);
    PLFLT *y = list_to_plflt(av[1], &ny);
    PLINT sym = (PLINT)to_double(av[2], "plot-points");
    if (!x || !y || nx != ny) { curry_error("plot-points: length mismatch"); }
    plpoin(nx, x, y, sym); return curry_void();
}
static curry_val fn_plot_histogram(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int n;
    PLFLT *data = list_to_plflt(av[0], &n);
    if (!data) curry_error("plot-histogram: empty data");
    plhist(n, data, (PLFLT)to_double(av[1],"plot-histogram"), (PLFLT)to_double(av[2],"plot-histogram"),
           (PLINT)to_double(av[3],"plot-histogram"), 0); return curry_void();
}
static curry_val fn_plot_error_y(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int nx, nymin, nymax;
    PLFLT *x = list_to_plflt(av[0], &nx), *ymin = list_to_plflt(av[1], &nymin), *ymax = list_to_plflt(av[2], &nymax);
    if (nx != nymin || nx != nymax) { curry_error("plot-error-y: length mismatch"); }
    plerry(nx, x, ymin, ymax); return curry_void();
}
static curry_val fn_plot_error_x(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int nxmin, nxmax, ny;
    PLFLT *xmin = list_to_plflt(av[0], &nxmin), *xmax = list_to_plflt(av[1], &nxmax), *y = list_to_plflt(av[2], &ny);
    if (nxmin != nxmax || nxmin != ny) { curry_error("plot-error-x: length mismatch"); }
    plerrx(nxmin, xmin, xmax, y); return curry_void();
}

/* ---- 3D plotting ---- */

static curry_val fn_plot_3d_init(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    PLFLT x1=(PLFLT)to_double(av[0],"plot-3d-init"), x2=(PLFLT)to_double(av[1],"plot-3d-init");
    PLFLT y1=(PLFLT)to_double(av[2],"plot-3d-init"), y2=(PLFLT)to_double(av[3],"plot-3d-init");
    PLFLT z1=(PLFLT)to_double(av[4],"plot-3d-init"), z2=(PLFLT)to_double(av[5],"plot-3d-init");
    PLFLT alt=(PLFLT)to_double(av[6],"plot-3d-init"), az=(PLFLT)to_double(av[7],"plot-3d-init");
    pladv(0); plvpor(0.0,1.0,0.0,0.9); plwind(-1.0,1.0,-0.9,1.1);
    plw3d(1.0,1.0,1.0,x1,x2,y1,y2,z1,z2,alt,az); return curry_void();
}
static curry_val fn_plot_3d_box(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    if (!curry_is_string(av[0]) || !curry_is_string(av[1]) || !curry_is_string(av[2]))
        curry_error("plot-3d-box: expected 3 strings");
    plbox3("bnstu",checked_string(av[0], 1, "plot-3d-box"),0.0,0, "bnstu",checked_string(av[1], 2, "plot-3d-box"),0.0,0,
           "bcdmnstuv",checked_string(av[2], 3, "plot-3d-box"),0.0,0); return curry_void();
}
static curry_val fn_plot_3d_line(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int nx, ny, nz;
    PLFLT *x=list_to_plflt(av[0],&nx), *y=list_to_plflt(av[1],&ny), *z=list_to_plflt(av[2],&nz);
    if (nx!=ny||nx!=nz){curry_error("plot-3d-line: length mismatch");}
    plline3(nx,x,y,z); return curry_void();
}
static curry_val fn_plot_3d_surface(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int nx,ny,nzc,nzr;
    PLFLT *x=list_to_plflt(av[0],&nx), *y=list_to_plflt(av[1],&ny);
    PLFLT **z=list_to_plflt2d(av[2],&nzc,&nzr);
    if(!x||!y||!z||nx!=nzc||ny!=nzr){curry_error("plot-3d-surface: dimension mismatch");}
    plsurf3d(x,y,(const PLFLT*const*)z,nx,ny,0,NULL,0); return curry_void();
}
static curry_val fn_plot_3d_mesh(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    int nx,ny,nzc,nzr;
    PLFLT *x=list_to_plflt(av[0],&nx), *y=list_to_plflt(av[1],&ny);
    PLFLT **z=list_to_plflt2d(av[2],&nzc,&nzr);
    if(!x||!y||!z||nx!=nzc||ny!=nzr){curry_error("plot-3d-mesh: dimension mismatch");}
    plmesh(x,y,(const PLFLT*const*)z,nx,ny,3); return curry_void();
}

/* ---- Layout ---- */

static curry_val fn_plot_subplot(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    plssub((PLINT)to_double(av[0],"plot-subplot"), (PLINT)to_double(av[1],"plot-subplot")); return curry_void();
}
static curry_val fn_plot_advance(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud; pladv(0); return curry_void();
}

/* ---- Annotations ---- */

static curry_val fn_plot_text(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    if (!curry_is_string(av[2])) curry_error("plot-text: expected string");
    plptex((PLFLT)to_double(av[0],"plot-text"), (PLFLT)to_double(av[1],"plot-text"),
           1.0, 0.0, 0.5, checked_string(av[2], 3, "plot-text")); return curry_void();
}
static curry_val fn_plot_mtex(int ac, curry_val *av, void *ud) {
    (void)ac; (void)ud;
    if (!curry_is_string(av[0]) || !curry_is_string(av[4]))
        curry_error("plot-mtex: expected strings for side and text");
    plmtex(checked_string(av[0], 1, "plot-mtex"), (PLFLT)to_double(av[1],"plot-mtex"),
           (PLFLT)to_double(av[2],"plot-mtex"), (PLFLT)to_double(av[3],"plot-mtex"),
           checked_string(av[4], 5, "plot-mtex")); return curry_void();
}

/* ---- Utilities ---- */

static curry_val fn_plot_clear(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud; plclear(); return curry_void();
}
static curry_val fn_plot_flush(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud; plflush(); return curry_void();
}
static curry_val fn_plot_version(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    char ver[80]; plgver(ver); return curry_make_string(ver);
}
static curry_val fn_plot_page_dimensions(int ac, curry_val *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    PLFLT xp, yp; PLINT xleng, yleng, xoff, yoff;
    plgpage(&xp, &yp, &xleng, &yleng, &xoff, &yoff);
    return curry_make_pair(curry_make_fixnum(xleng), curry_make_fixnum(yleng));
}

/* ---- Module init ---- */

void curry_module_init(CurryVM *vm) {
#define DEF(name, fn, mn, mx) curry_define_fn(vm, name, fn, mn, mx, NULL)
    DEF("plot-init",              fn_plot_init,           0, 0);
    DEF("plot-end",               fn_plot_end,            0, 0);
    DEF("plot-device",            fn_plot_device,         1, 1);
    DEF("plot-output",            fn_plot_output,         1, 1);
    DEF("plot-font-size",         fn_plot_font_size,      1, 1);
    DEF("plot-env",               fn_plot_env,            4, 4);
    DEF("plot-env-log",           fn_plot_env_log,        5, 5);
    DEF("plot-labels",            fn_plot_labels,         3, 3);
    DEF("plot-box",               fn_plot_box,            2, 2);
    DEF("plot-color",             fn_plot_color,          1, 1);
    DEF("plot-color-rgb",         fn_plot_color_rgb,      3, 3);
    DEF("plot-width",             fn_plot_width,          1, 1);
    DEF("plot-background-color",  fn_plot_bg_color,       3, 3);
    DEF("plot-line",              fn_plot_line,           2, 2);
    DEF("plot-points",            fn_plot_points,         3, 3);
    DEF("plot-histogram",         fn_plot_histogram,      4, 4);
    DEF("plot-error-y",           fn_plot_error_y,        3, 3);
    DEF("plot-error-x",           fn_plot_error_x,        3, 3);
    DEF("plot-3d-init",           fn_plot_3d_init,        8, 8);
    DEF("plot-3d-box",            fn_plot_3d_box,         3, 3);
    DEF("plot-3d-line",           fn_plot_3d_line,        3, 3);
    DEF("plot-3d-surface",        fn_plot_3d_surface,     3, 3);
    DEF("plot-3d-mesh",           fn_plot_3d_mesh,        3, 3);
    DEF("plot-subplot",           fn_plot_subplot,        2, 2);
    DEF("plot-advance",           fn_plot_advance,        0, 0);
    DEF("plot-text",              fn_plot_text,           3, 3);
    DEF("plot-mtex",              fn_plot_mtex,           5, 5);
    DEF("plot-clear",             fn_plot_clear,          0, 0);
    DEF("plot-flush",             fn_plot_flush,          0, 0);
    DEF("plot-version",           fn_plot_version,        0, 0);
    DEF("plot-page-dimensions",   fn_plot_page_dimensions, 0, 0);
#undef DEF
}
