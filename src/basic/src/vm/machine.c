/*
 * machine.c - the built-in Machine class
 *
 * Machine is a thin BASIC-facing wrapper over SgTarget's screen, text and
 * HID hooks.  It has no fields of its own: every member is dispatched by
 * name, so the class works identically on every target.  Targets that do
 * not provide a capability return a harmless value (-1 / 0 / false).
 */
#include "sgbasic/vm.h"

#include <math.h>
#include <string.h>
#include <strings.h>

#define MACHINE_NAME "MACHINE"

bool vm_is_machine(const VM *vm, int type_id) {
    if ((((!vm->code) || (type_id < 0)) || (type_id >= vm->code->ntypes)))
        return false;
    return (!strcmp(vm->code->types[type_id].name, MACHINE_NAME));
}

static int machine_mode(VM *vm) {
    SgTarget *t = vm->target;
    return (((t && t->screen_mode) ? t->screen_mode(t->ctx) : 1));
}

static int machine_width(VM *vm) {
    SgTarget *t = vm->target;
    if ((t && t->screen_width))
        return t->screen_width(t->ctx);
    switch ((machine_mode(vm) & 0xFF)) {
    case 7:
        return 320;
    case 5:
    case 6:
        return 320;
    default:
        return 640;
    }
}

static int machine_height(VM *vm) {
    SgTarget *t = vm->target;
    if ((t && t->screen_height))
        return t->screen_height(t->ctx);
    switch ((machine_mode(vm) & 0xFF)) {
    case 7:
        return 200;
    case 5:
    case 6:
        return 240;
    default:
        return 480;
    }
}

static int machine_bits(VM *vm) {
    SgTarget *t = vm->target;
    if ((t && t->screen_bits))
        return t->screen_bits(t->ctx);
    switch ((machine_mode(vm) & 0xFF)) {
    case 7:
        return 8;
    case 3:
        return 8;
    case 4:
        return 4;
    default:
        return 16;
    }
}

static int machine_text_cols(VM *vm) {
    SgTarget *t = vm->target;
    if (((t && t->text_width) && (t->text_width(t->ctx) > 0)))
        return t->text_width(t->ctx);
    return 80;
}

static int machine_text_rows(VM *vm) {
    SgTarget *t = vm->target;
    if ((t && t->text_rows))
        return t->text_rows(t->ctx);
    return 30;
}

static unsigned machine_text_attr(VM *vm) {
    SgTarget *t = vm->target;
    return (((t && t->text_attr) ? t->text_attr(t->ctx) : 0));
}

static unsigned machine_ms(VM *vm) {
    SgTarget *t = vm->target;
    if ((t && t->milliseconds))
        return t->milliseconds(t->ctx);
    if ((t && t->monotonic))
        return (unsigned)(t->monotonic(t->ctx) * 1000.0);
    return 0;
}

static bool machine_pad(VM *vm, int index, SgPadInfo *out) {
    SgTarget *t = vm->target;
    if ((!out))
        return false;
    memset(out, 0, sizeof(*out));
    if (((index < 0) || (index >= 4)))
        return false;
    return ((((t && t->pad_info) && t->pad_info(t->ctx, index, out)) &&
             out->connected));
}

static void machine_mouse(VM *vm, SgMouseInfo *out) {
    SgTarget *t = vm->target;
    if ((!out))
        return;
    memset(out, 0, sizeof(*out));
    if ((t && t->mouse_info))
        t->mouse_info(t->ctx, out);
}

static void machine_tablet(VM *vm, SgTabletInfo *out) {
    SgTarget *t = vm->target;
    if ((!out))
        return;
    memset(out, 0, sizeof(*out));
    if ((t && t->tablet_info))
        t->tablet_info(t->ctx, out);
}

static const char *lowres_suffix(const char *name) {
    if ((!strncmp(name, "LOWRES", 6)))
        return ((name + 6));
    if ((!strncmp(name, "LR", 2)))
        return ((name + 2));
    return NULL;
}

static int gadget_count(VM *vm) {
    int n = 0;
    SgPadInfo p;
    for (int i = 0; (i < 4); (i++))
        if (machine_pad(vm, i, (&p)))
            n++;
    return n;
}

static bool machine_property_get(VM *vm, const char *name, Value *out) {
    SgTarget *t = vm->target;
    if (((!strcmp(name, "MODE")) || (!strcmp(name, "SCREEN")))) {
        *out = value_int(machine_mode(vm));
    } else if (((!strcmp(name, "WIDTH")) || (!strcmp(name, "SCREENWIDTH")))) {
        *out = value_int(machine_width(vm));
    } else if (((!strcmp(name, "HEIGHT")) || (!strcmp(name, "SCREENHEIGHT")))) {
        *out = value_int(machine_height(vm));
    } else if (((!strcmp(name, "BITS")) || (!strcmp(name, "SCREENBITS")))) {
        *out = value_int(machine_bits(vm));
    } else if (((!strcmp(name, "PAGES")) || (!strcmp(name, "FBPAGES")))) {
        *out = value_int(((t && t->fb_pages) ? t->fb_pages(t->ctx) : 0));
    } else if (((!strcmp(name, "DISPPAGE")) ||
                (!strcmp(name, "DISPLAYPAGE")))) {
        *out =
            value_int(((t && t->display_page) ? t->display_page(t->ctx) : 0));
    } else if ((!strcmp(name, "WRITEPAGE"))) {
        *out = value_int(((t && t->write_page) ? t->write_page(t->ctx) : 0));
    } else if ((!strcmp(name, "FBVISIBLE"))) {
        *out = value_int(
            (((t && t->fb_visible) && t->fb_visible(t->ctx)) ? -1 : 0));
    } else if ((!strcmp(name, "TEXTVISIBLE"))) {
        *out = value_int(
            (((t && t->text_visible) && t->text_visible(t->ctx)) ? -1 : 0));
    } else if (((!strcmp(name, "FRAME")) || (!strcmp(name, "FRAMECOUNT")))) {
        *out = value_num(((t && t->frame_count) ? t->frame_count(t->ctx) : 0));
    } else if (((!strcmp(name, "MS")) || (!strcmp(name, "MILLISECONDS")))) {
        *out = value_num(machine_ms(vm));
    } else if (((!strcmp(name, "TEXTCOLS")) || (!strcmp(name, "TEXTWIDTH")))) {
        *out = value_int(machine_text_cols(vm));
    } else if (((!strcmp(name, "TEXTROWS")) || (!strcmp(name, "TEXTHEIGHT")))) {
        *out = value_int(machine_text_rows(vm));
    } else if (((!strcmp(name, "TEXTATTR")) || (!strcmp(name, "ATTR")))) {
        *out = value_num(machine_text_attr(vm));
    } else if (((!strcmp(name, "CURSORX")) || (!strcmp(name, "CURSORY")))) {
        unsigned x = 0, y = 0;
        if ((t && t->text_cursor))
            t->text_cursor(t->ctx, (&x), (&y));
        *out = value_int(((!strcmp(name, "CURSORX")) ? (int)x : (int)y));
    } else if (lowres_suffix(name)) {
        const char *lr = lowres_suffix(name);
        if ((!strcmp(lr, "READY"))) {
            *out = value_int(
                (((t && t->lowres_ready) && t->lowres_ready(t->ctx)) ? -1 : 0));
        } else if ((!strcmp(lr, "PLANES"))) {
            *out = value_int(
                ((t && t->lowres_planes) ? t->lowres_planes(t->ctx) : 0));
        } else if ((!strcmp(lr, "PALETTES"))) {
            *out = value_int(
                ((t && t->lowres_palettes) ? t->lowres_palettes(t->ctx) : 0));
        } else if ((!strcmp(lr, "TILES"))) {
            *out = value_int(
                ((t && t->lowres_tiles) ? t->lowres_tiles(t->ctx) : 0));
        } else {
            return false;
        }
    } else if ((!strcmp(name, "PADCOUNT"))) {
        *out = value_int(gadget_count(vm));
    } else if ((!strcmp(name, "KEYBOARD"))) {
        *out = value_int(
            (((t && t->keyboard_connected) && t->keyboard_connected(t->ctx))
                 ? -1
                 : 0));
    } else if ((!strcmp(name, "MOUSECONNECTED"))) {
        SgMouseInfo m;
        machine_mouse(vm, (&m));
        *out = value_int((m.connected ? -1 : 0));
    } else if (((((!strcmp(name, "MOUSEX")) || (!strcmp(name, "MOUSEY"))) ||
                 (!strcmp(name, "MOUSEBUTTONS"))) ||
                (!strcmp(name, "MOUSEWHEEL")))) {
        SgMouseInfo m;
        machine_mouse(vm, (&m));
        if ((!strcmp(name, "MOUSEX")))
            *out = value_num(m.x);
        else if ((!strcmp(name, "MOUSEY")))
            *out = value_num(m.y);
        else if ((!strcmp(name, "MOUSEBUTTONS")))
            *out = value_num(m.buttons);
        else
            *out = value_num(m.wheel);
    } else if ((!strncmp(name, "TABLET", 6))) {
        SgTabletInfo tb;
        machine_tablet(vm, (&tb));
        if ((!strcmp(name, "TABLETCONNECTED")))
            *out = value_int((tb.connected ? -1 : 0));
        else if ((!strcmp(name, "TABLETREADY")))
            *out = value_int((tb.ready ? -1 : 0));
        else if ((!strcmp(name, "TABLETPROXIMITY")))
            *out = value_int((tb.proximity ? -1 : 0));
        else if ((!strcmp(name, "TABLETTIP")))
            *out = value_int((tb.tip ? -1 : 0));
        else if ((!strcmp(name, "TABLETBUTTON1")))
            *out = value_int((tb.button1 ? -1 : 0));
        else if ((!strcmp(name, "TABLETBUTTON2")))
            *out = value_int((tb.button2 ? -1 : 0));
        else if ((!strcmp(name, "TABLETTOOL")))
            *out = value_int((int)tb.tool);
        else if ((!strcmp(name, "TABLETPAD")))
            *out = value_num(tb.pad);
        else if ((!strcmp(name, "TABLETX")))
            *out = value_num(tb.x);
        else if ((!strcmp(name, "TABLETY")))
            *out = value_num(tb.y);
        else if ((!strcmp(name, "TABLETPRESSURE")))
            *out = value_num(tb.pressure);
        else if ((!strcmp(name, "TABLETXMAX")))
            *out = value_num(tb.x_max);
        else if ((!strcmp(name, "TABLETYMAX")))
            *out = value_num(tb.y_max);
        else if ((!strcmp(name, "TABLETPRESSUREMAX")))
            *out = value_num(tb.pressure_max);
        else if ((!strcmp(name, "TABLETWHEEL")))
            *out = value_num(tb.wheel);
        else if ((!strcmp(name, "TABLETNAME")))
            *out = value_str_cstr((tb.name ? tb.name : ""));
        else
            return false;
    } else {
        return false;
    }
    return true;
}

static const Value *arg_at(VM *vm, const CallSpec *spec, const ExecCtx *cx,
                           int index) {
    if ((((!spec) || (index < 0)) || (index >= spec->nargs)))
        return NULL;
    const CallArg *ca = (&vm->code->callargs[(spec->arg_start + index)]);
    if ((ca->kind == 1)) {
        const LValue *lv = (&vm->code->lvalues[ca->lv]);
        vm->arg_tmp = vm_lvalue_read(
            vm, lv,
            cx->base); /* not static: the sgnano firmware build keeps static data in scarce SRAM */
        return (&vm->arg_tmp);
    }
    return (&vm->regs[(cx->base + ca->reg)]);
}

static int32_t arg_int(VM *vm, const Value *args, int argc, int index,
                       int32_t def) {
    if (((index < 0) || (index >= argc)))
        return def;
    const Value *v = (&args[index]);
    if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
         (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    if ((v->type == VT_EMPTY))
        return 0;
    double d = trunc(v->num);
    if (((d < -2147483648.0) || (d > 2147483647.0)))
        vm_error(vm, ERR_FC);
    return (int32_t)d;
}

static const char *arg_str(VM *vm, const Value *args, int argc, int index) {
    if (((index < 0) || (index >= argc)))
        return "";
    const Value *v = (&args[index]);
    if ((v->type == VT_EMPTY))
        return "";
    if ((v->type != VT_STRING))
        vm_error(vm, ERR_TM);
    return v->s;
}

static Value out_bool(bool b) {
    return value_int((b ? -1 : 0));
}

static Value out_int(int32_t v) {
    return value_num((double)v);
}

/* r, g, b (0..255) to a pixel value, as Machine.RGB. */
static unsigned machine_rgb(VM *vm, int r, int g, int b) {
    SgTarget *t = vm->target;
    r = (((r < 0) ? 0 : ((r > 255) ? 255 : r)));
    g = (((g < 0) ? 0 : ((g > 255) ? 255 : g)));
    b = (((b < 0) ? 0 : ((b > 255) ? 255 : b)));
    if ((t && t->rgb))
        return t->rgb(t->ctx, (unsigned)r, (unsigned)g, (unsigned)b);
    return (((((unsigned)(r >> 3) << 10) | ((unsigned)(g >> 3) << 5)) |
             (unsigned)(b >> 3)));
}

static bool machine_dispatch(VM *vm, const char *name, const Value *args,
                             int argc, Value *out) {
    SgTarget *t = vm->target;
    if (((argc == 0) && machine_property_get(vm, name, out)))
        return true;

    const char *lr = lowres_suffix(name);
    if ((lr && (((strcmp(lr, "READY") && strcmp(lr, "PLANES")) &&
                 strcmp(lr, "PALETTES")) &&
                strcmp(lr, "TILES")))) {
        if ((((!strcmp(lr, "PATTERN")) && (argc == 2)) &&
             (args[1].type == VT_STRING))) {
            /* LrPattern tile, data$: the bytes in order from tile (64 a
             * tile, like Ruby's pattern(tile, data); sgnano 2026-11-01) */
            int tile = arg_int(vm, args, argc, 0, 0);
            for (int k = 0; (k < args[1].len); (k++))
                if ((t && t->lowres_pattern_set))
                    t->lowres_pattern_set(t->ctx, (tile + (k / 64)), (k % 8),
                                          ((k / 8) % 8),
                                          (unsigned char)args[1].s[k]);
            *out = value_int(args[1].len);
        } else if ((!strcmp(lr, "PATTERN"))) {
            int tile = arg_int(vm, args, argc, 0, 0);
            int x = arg_int(vm, args, argc, 1, 0);
            int y = arg_int(vm, args, argc, 2, 0);
            if ((argc >= 4)) {
                int c = arg_int(vm, args, argc, 3, 0);
                if ((t && t->lowres_pattern_set))
                    t->lowres_pattern_set(t->ctx, tile, x, y, c);
                *out = value_int(c);
            } else {
                *out =
                    value_int(((t && t->lowres_pattern_get)
                                   ? t->lowres_pattern_get(t->ctx, tile, x, y)
                                   : -1));
            }
        } else if (((!strcmp(lr, "MAP")) || (!strcmp(lr, "MAPGET")))) {
            int plane = arg_int(vm, args, argc, 0, 0);
            int x = arg_int(vm, args, argc, 1, 0);
            int y = arg_int(vm, args, argc, 2, 0);
            if (((argc >= 4) && (!strcmp(lr, "MAP")))) {
                /* LrMap pl,x,y,cell  or  LrMap pl,x,y,tile,pal[,hflip[,vflip]] (Ruby's map) */
                unsigned c = (unsigned)arg_int(vm, args, argc, 3, 0);
                if ((argc >= 5))
                    c = (((((c & 0x3FFu) |
                            ((unsigned)(arg_int(vm, args, argc, 4, 0) & 15)
                             << 12)) |
                           (((argc >= 6) && value_truth((&args[5]))) ? 0x400u
                                                                     : 0u)) |
                          (((argc >= 7) && value_truth((&args[6]))) ? 0x800u
                                                                    : 0u)));
                if ((t && t->lowres_map_set))
                    t->lowres_map_set(t->ctx, plane, x, y, c);
                *out = value_num(c);
            } else {
                unsigned c = (((t && t->lowres_map_get)
                                   ? t->lowres_map_get(t->ctx, plane, x, y)
                                   : 0));
                /* LrMapGet(pl,x,y[, "tile" / "pal" / "hflip" / "vflip"]): Ruby's map_get gives [tile, pal, hflip, vflip] */
                if (((argc >= 4) && (args[3].type == VT_STRING))) {
                    const char *k = args[3].s;
                    if ((!strcasecmp(k, "tile")))
                        *out = value_num((c & 0x3FFu));
                    else if ((!strcasecmp(k, "pal")))
                        *out = value_num(((c >> 12) & 15u));
                    else if ((!strcasecmp(k, "hflip")))
                        *out = value_int(((c & 0x400u) ? -1 : 0));
                    else if ((!strcasecmp(k, "vflip")))
                        *out = value_int(((c & 0x800u) ? -1 : 0));
                    else
                        vm_error(vm, ERR_FC);
                } else {
                    *out = value_num(c);
                }
            }
        } else if ((!strcmp(lr, "PALETTE"))) {
            int pal = arg_int(vm, args, argc, 0, 0);
            int index = arg_int(vm, args, argc, 1, 0);
            if ((argc >= 3)) {
                /* LrPalette pal,i,color  or  LrPalette pal,i,r,g,b (Ruby's palette) */
                int c =
                    (((argc >= 5)
                          ? (int)machine_rgb(vm, arg_int(vm, args, argc, 2, 0),
                                             arg_int(vm, args, argc, 3, 0),
                                             arg_int(vm, args, argc, 4, 0))
                          : arg_int(vm, args, argc, 2, 0)));
                if ((t && t->lowres_palette_set))
                    t->lowres_palette_set(t->ctx, pal, index, (unsigned)c);
                *out = value_int(c);
            } else {
                *out =
                    value_int(((t && t->lowres_palette_get)
                                   ? t->lowres_palette_get(t->ctx, pal, index)
                                   : -1));
            }
        } else if ((!strcmp(lr, "SCROLL"))) {
            int plane = arg_int(vm, args, argc, 0, 0);
            int sx = arg_int(vm, args, argc, 1, 0);
            int sy = arg_int(vm, args, argc, 2, 0);
            if ((t && t->lowres_scroll))
                t->lowres_scroll(t->ctx, plane, sx, sy);
            *out = value_empty();
        } else if (((!strcmp(lr, "SHOW")) || (!strcmp(lr, "BGVISIBLE")))) {
            int plane = arg_int(vm, args, argc, 0, 0);
            bool on = (((argc > 1) && value_truth((&args[1]))));
            if ((t && t->lowres_show))
                t->lowres_show(t->ctx, plane, on);
            *out = value_empty();
        } else if (((!strcmp(lr, "OBJSHOW")) ||
                    ((!strcmp(lr, "OBJVISIBLE")) && (argc > 0)))) {
            bool on = (((argc > 0) && value_truth((&args[0]))));
            if ((t && t->lowres_obj_show))
                t->lowres_obj_show(t->ctx, on);
            *out = value_empty();
        } else if ((!strcmp(lr, "COMMIT"))) {
            if ((t && t->lowres_commit))
                t->lowres_commit(t->ctx);
            *out = value_empty();
        } else if ((!strcmp(lr, "M7ACTIVE"))) {
            *out = value_int(
                (((t && t->lowres_m7_active) && t->lowres_m7_active(t->ctx))
                     ? -1
                     : 0));
        } else if ((!strcmp(lr, "M7AFFINE"))) {
            /* LrM7Affine a,b,c,d,tx,ty: 24.8 固定小数点（1.0 = 256） */
            if ((t && t->lowres_m7_set_affine))
                t->lowres_m7_set_affine(t->ctx, arg_int(vm, args, argc, 0, 0),
                                        arg_int(vm, args, argc, 1, 0),
                                        arg_int(vm, args, argc, 2, 0),
                                        arg_int(vm, args, argc, 3, 0),
                                        arg_int(vm, args, argc, 4, 0),
                                        arg_int(vm, args, argc, 5, 0));
            *out = value_empty();
        } else if ((!strcmp(lr, "M7SET"))) {
            /* LrM7Set a,b,c,d,cx,cy,shx,svy: SNES 式の中心とスクロール（画素） */
            if ((t && t->lowres_m7_set_matrix))
                t->lowres_m7_set_matrix(t->ctx, arg_int(vm, args, argc, 0, 0),
                                        arg_int(vm, args, argc, 1, 0),
                                        arg_int(vm, args, argc, 2, 0),
                                        arg_int(vm, args, argc, 3, 0),
                                        arg_int(vm, args, argc, 4, 0),
                                        arg_int(vm, args, argc, 5, 0),
                                        arg_int(vm, args, argc, 6, 0),
                                        arg_int(vm, args, argc, 7, 0));
            *out = value_empty();
        } else if ((!strcmp(lr, "M7LINE"))) {
            /* LrM7Line l,u0,v0,du,dv */
            if ((t && t->lowres_m7_set_line))
                t->lowres_m7_set_line(t->ctx, arg_int(vm, args, argc, 0, 0),
                                      arg_int(vm, args, argc, 1, 0),
                                      arg_int(vm, args, argc, 2, 0),
                                      arg_int(vm, args, argc, 3, 0),
                                      arg_int(vm, args, argc, 4, 0));
            *out = value_empty();
        } else if ((!strcmp(lr, "M7CLEAR"))) {
            if ((t && t->lowres_m7_clear))
                t->lowres_m7_clear(t->ctx);
            *out = value_empty();
        } else if ((!strcmp(lr, "M7BEGIN"))) {
            if ((t && t->lowres_m7_begin))
                t->lowres_m7_begin(t->ctx);
            *out = value_empty();
        } else if ((!strcmp(lr, "M7COMMIT"))) {
            if ((t && t->lowres_m7_commit))
                t->lowres_m7_commit(t->ctx);
            *out = value_empty();
        } else if ((!strcmp(lr, "M7OVER"))) {
            /* LrM7Over [mode]: 引数なしで読む（0 = wrap、1 = transparent） */
            if ((argc >= 1)) {
                if ((t && t->lowres_m7_set_over))
                    t->lowres_m7_set_over(t->ctx,
                                          arg_int(vm, args, argc, 0, 0));
                *out = value_int(arg_int(vm, args, argc, 0, 0));
            } else {
                *out = value_int(((t && t->lowres_m7_get_over)
                                      ? t->lowres_m7_get_over(t->ctx)
                                      : 0));
            }
        } else if ((!strcmp(lr, "M7PLANE"))) {
            /* LrM7Plane [plane]: アフィン変換する BG 面（0〜3）。引数なしで読む */
            if ((argc >= 1)) {
                if ((t && t->lowres_m7_set_plane))
                    t->lowres_m7_set_plane(t->ctx,
                                           arg_int(vm, args, argc, 0, 0));
                *out = value_int(arg_int(vm, args, argc, 0, 0));
            } else {
                *out = value_int(((t && t->lowres_m7_get_plane)
                                      ? t->lowres_m7_get_plane(t->ctx)
                                      : 0));
            }
        } else {
            return false;
        }
        return true;
    }

    if (((!strcmp(name, "MODE")) || (!strcmp(name, "SCREEN")))) {
        int mode = arg_int(vm, args, argc, 0, machine_mode(vm));
        if ((((((mode & 0xFF) > 9) || (!t)) || (!t->set_screen_mode)) ||
             (t->set_screen_mode(t->ctx, mode) != 0)))
            vm_error(vm, ERR_FC);
        *out = value_int(mode);
    } else if ((!strcmp(name, "COLOR"))) {
        int fg = arg_int(vm, args, argc, 0, 7);
        int bg = arg_int(vm, args, argc, 1, -1);
        if ((t && t->set_color))
            t->set_color(t->ctx, fg, bg);
        *out = value_empty();
    } else if ((!strcmp(name, "ATTR"))) {
        int attr = arg_int(vm, args, argc, 0, 0);
        if ((t && t->set_text_attr))
            t->set_text_attr(t->ctx, (unsigned)attr);
        *out = value_empty();
    } else if ((!strcmp(name, "CLS"))) {
        int color = arg_int(vm, args, argc, 0, 0);
        if ((t && t->text_clear))
            t->text_clear(t->ctx, machine_text_attr(vm));
        if ((t && t->clear_color))
            t->clear_color(t->ctx, color);
        else if ((t && t->clear_screen))
            t->clear_screen(t->ctx);
        *out = value_empty();
    } else if ((!strcmp(name, "PSET"))) {
        int x = arg_int(vm, args, argc, 0, 0);
        int y = arg_int(vm, args, argc, 1, 0);
        int c = arg_int(vm, args, argc, 2, 15);
        *out = value_int(((t && t->pset) ? t->pset(t->ctx, x, y, c) : -1));
    } else if ((!strcmp(name, "PGET"))) {
        int x = arg_int(vm, args, argc, 0, 0);
        int y = arg_int(vm, args, argc, 1, 0);
        *out = value_int(((t && t->pget) ? t->pget(t->ctx, x, y) : -1));
    } else if ((!strcmp(name, "LINE"))) {
        int x0 = arg_int(vm, args, argc, 0, 0),
            y0 = arg_int(vm, args, argc, 1, 0);
        int x1 = arg_int(vm, args, argc, 2, 0),
            y1 = arg_int(vm, args, argc, 3, 0);
        int c = arg_int(vm, args, argc, 4, 15);
        *out = value_int(((t && t->draw_line)
                              ? t->draw_line(t->ctx, x0, y0, x1, y1, c)
                              : -1));
    } else if ((!strcmp(name, "RECT"))) {
        int x = arg_int(vm, args, argc, 0, 0),
            y = arg_int(vm, args, argc, 1, 0);
        int w = arg_int(vm, args, argc, 2, 0),
            h = arg_int(vm, args, argc, 3, 0);
        int c = arg_int(vm, args, argc, 4, 15);
        *out = value_int(
            ((t && t->draw_rect) ? t->draw_rect(t->ctx, x, y, w, h, c) : -1));
    } else if ((!strcmp(name, "FILLRECT"))) {
        int x = arg_int(vm, args, argc, 0, 0),
            y = arg_int(vm, args, argc, 1, 0);
        int w = arg_int(vm, args, argc, 2, 0),
            h = arg_int(vm, args, argc, 3, 0);
        int c = arg_int(vm, args, argc, 4, 15);
        *out = value_int(((t && t->draw_fill_rect)
                              ? t->draw_fill_rect(t->ctx, x, y, w, h, c)
                              : -1));
    } else if ((!strcmp(name, "TRIANGLE"))) {
        int x0 = arg_int(vm, args, argc, 0, 0),
            y0 = arg_int(vm, args, argc, 1, 0);
        int x1 = arg_int(vm, args, argc, 2, 0),
            y1 = arg_int(vm, args, argc, 3, 0);
        int x2 = arg_int(vm, args, argc, 4, 0),
            y2 = arg_int(vm, args, argc, 5, 0);
        int c = arg_int(vm, args, argc, 6, 15);
        *out =
            value_int(((t && t->draw_triangle)
                           ? t->draw_triangle(t->ctx, x0, y0, x1, y1, x2, y2, c)
                           : -1));
    } else if ((!strcmp(name, "FILLTRIANGLE"))) {
        int x0 = arg_int(vm, args, argc, 0, 0),
            y0 = arg_int(vm, args, argc, 1, 0);
        int x1 = arg_int(vm, args, argc, 2, 0),
            y1 = arg_int(vm, args, argc, 3, 0);
        int x2 = arg_int(vm, args, argc, 4, 0),
            y2 = arg_int(vm, args, argc, 5, 0);
        int c = arg_int(vm, args, argc, 6, 15);
        *out = value_int(
            ((t && t->draw_fill_triangle)
                 ? t->draw_fill_triangle(t->ctx, x0, y0, x1, y1, x2, y2, c)
                 : -1));
    } else if (((!strcmp(name, "WAITFRAMES")) || (!strcmp(name, "VSYNC")))) {
        int n = arg_int(vm, args, argc, 0, 1);
        if ((n < 0))
            n = 0;
        if ((t && t->wait_frames))
            t->wait_frames(t->ctx, (unsigned)n);
        *out = value_empty();
    } else if ((!strcmp(name, "RGB"))) {
        int r = arg_int(vm, args, argc, 0, 0);
        int g = arg_int(vm, args, argc, 1, 0);
        int b = arg_int(vm, args, argc, 2, 0);
        if ((r < 0))
            r = 0;
        if ((r > 255))
            r = 255;
        if ((g < 0))
            g = 0;
        if ((g > 255))
            g = 255;
        if ((b < 0))
            b = 0;
        if ((b > 255))
            b = 255;
        unsigned fallback =
            (((((unsigned)(r >> 3) << 10) | ((unsigned)(g >> 3) << 5)) |
              (unsigned)(b >> 3)));
        *out = value_num(((t && t->rgb) ? t->rgb(t->ctx, (unsigned)r,
                                                 (unsigned)g, (unsigned)b)
                                        : fallback));
    } else if ((!strcmp(name, "PALETTE"))) {
        int i = arg_int(vm, args, argc, 0, 0);
        if ((argc >= 2)) {
            int c = arg_int(vm, args, argc, 1, 0);
            if ((t && t->palette_set))
                t->palette_set(t->ctx, i, (unsigned)c);
            *out = out_int(c);
        } else {
            *out = value_int(
                ((t && t->palette_get) ? t->palette_get(t->ctx, i) : -1));
        }
    } else if ((!strcmp(name, "TEXTPUT"))) {
        int col = arg_int(vm, args, argc, 0, 0);
        int row = arg_int(vm, args, argc, 1, 0);
        const char *s = arg_str(vm, args, argc, 2);
        int attr = arg_int(vm, args, argc, 3, (int32_t)machine_text_attr(vm));
        *out =
            value_int(((t && t->text_put)
                           ? (int)t->text_put(t->ctx, (unsigned)col,
                                              (unsigned)row, s, (unsigned)attr)
                           : 0));
    } else if (((!strcmp(name, "TEXTGET")) || (!strcmp(name, "TEXTATTRAT")))) {
        int col = arg_int(vm, args, argc, 0, 0);
        int row = arg_int(vm, args, argc, 1, 0);
        unsigned cp = 0, attr = 0;
        bool ok = ((
            (t && t->text_get) &&
            t->text_get(t->ctx, (unsigned)col, (unsigned)row, (&cp), (&attr))));
        *out = value_num(
            (ok ? (double)((!strcmp(name, "TEXTGET")) ? cp : attr) : -1.0));
    } else if ((!strcmp(name, "TEXTCLEAR"))) {
        unsigned attr = (unsigned)arg_int(vm, args, argc, 0,
                                          (int32_t)machine_text_attr(vm));
        if ((t && t->text_clear))
            t->text_clear(t->ctx, attr);
        *out = value_empty();
    } else if ((!strcmp(name, "LOCATE"))) {
        int x = arg_int(vm, args, argc, 0, 0);
        int y = arg_int(vm, args, argc, 1, 0);
        if ((t && t->text_locate))
            t->text_locate(t->ctx, (unsigned)x, (unsigned)y);
        *out = value_empty();
    } else if ((!strcmp(name, "KEY"))) {
        int wait = arg_int(vm, args, argc, 0, 0);
        *out = value_int((wait ? vm_getkey(vm) : vm_pollkey(vm)));
    } else if ((!strcmp(name, "WAITKEY"))) {
        *out = value_int(vm_getkey(vm));
    } else if ((!strcmp(name, "KEYDOWN"))) {
        int key = arg_int(vm, args, argc, 0, 0);
        *out = out_bool(((t && t->key_down) && t->key_down(t->ctx, key)));
    } else if ((!strcmp(name, "PADCONNECTED"))) {
        int i = arg_int(vm, args, argc, 0, 0);
        SgPadInfo p;
        *out = out_bool(machine_pad(vm, i, (&p)));
    } else if (((((((!strcmp(name, "PADVID")) || (!strcmp(name, "PADPID"))) ||
                   (!strcmp(name, "PADHAT"))) ||
                  (!strcmp(name, "PADBUTTONS"))) ||
                 (!strcmp(name, "PADBUTTONSN"))) ||
                (!strcmp(name, "PADAXESMASK")))) {
        int i = arg_int(vm, args, argc, 0, 0);
        SgPadInfo p;
        if ((!machine_pad(vm, i, (&p)))) {
            *out = value_int(0);
        } else if ((!strcmp(name, "PADVID"))) {
            *out = value_num(p.vid);
        } else if ((!strcmp(name, "PADPID"))) {
            *out = value_num(p.pid);
        } else if ((!strcmp(name, "PADHAT"))) {
            *out = value_int(p.hat);
        } else if ((!strcmp(name, "PADBUTTONS"))) {
            *out = value_num(p.buttons);
        } else if ((!strcmp(name, "PADBUTTONSN"))) {
            *out = value_int(p.buttons_n);
        } else {
            *out = value_num(p.axes_mask);
        }
    } else if ((!strcmp(name, "PADAXISRAW"))) {
        int i = arg_int(vm, args, argc, 0, 0);
        int axis = arg_int(vm, args, argc, 1, 0);
        SgPadInfo p;
        int v = 0;
        if ((((machine_pad(vm, i, (&p)) && (axis >= 0)) && (axis < 6)) &&
             (p.axes_mask & (1u << axis))))
            v = p.axis[axis];
        *out = value_int(v);
    } else if ((!strcmp(name, "PADAXIS"))) {
        /* -1.0..1.0 with a dead zone (default 0.15), as Ruby's pad_axis
         * (sgnano 2026-11-01; the raw -127..127 is PadAxisRaw) */
        int i = arg_int(vm, args, argc, 0, 0);
        int axis = arg_int(vm, args, argc, 1, 0);
        double dead = (((argc > 2) ? args[2].num : 0.15));
        if (((axis < 0) || (axis > 5)))
            vm_error(vm, ERR_FC);
        SgPadInfo p;
        double x = 0.0;
        if ((machine_pad(vm, i, (&p)) && (p.axes_mask & (1u << axis)))) {
            x = ((p.axis[axis] / 127.0));
            if ((x > 1.0))
                x = 1.0;
            if ((x < -1.0))
                x = -1.0;
            double m = (((x < 0) ? (-x) : x));
            if ((m <= dead))
                x = 0.0;
            else
                x = (((((x < 0) ? -1.0 : 1.0) * (m - dead)) / (1.0 - dead)));
        }
        *out = value_double(x);
    } else {
        return false;
    }
    return true;
}

/* Members the target adds (SgTarget.machine_ext; sgnano 2026-11-01). */
static bool machine_ext(VM *vm, const char *name, const Value *args, int argc,
                        Value *out) {
    SgTarget *t = vm->target;
    if (((!t) || (!t->machine_ext)))
        return false;
    SgExtArgs a;
    memset((&a), 0, sizeof(a));
    a.argc = (((argc > 16) ? 16 : argc));
    for (int i = 0; (i < a.argc); (i++)) {
        if ((args[i].type == VT_STRING)) {
            a.str[i] = args[i].s;
            a.len[i] = args[i].len;
        } else {
            a.num[i] = args[i].num;
        }
    }
    SgExtOut o;
    memset((&o), 0, sizeof(o));
    if ((!t->machine_ext(t->ctx, name, (&a), (&o))))
        return false;
    *out = ((o.is_str ? value_str(o.str, o.len) : value_num(o.num)));
    return true;
}

bool vm_machine_get(VM *vm, const char *name, Value *out) {
    if (machine_property_get(vm, name, out))
        return true;
    if (machine_dispatch(vm, name, NULL, 0, out))
        return true;
    return machine_ext(vm, name, NULL, 0, out);
}

bool vm_machine_set(VM *vm, const char *name, const Value *v) {
    SgTarget *t = vm->target;
    if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
         (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    int32_t iv = (int32_t)trunc(v->num);
    bool on = value_truth(v);
    if (((!strcmp(name, "MODE")) || (!strcmp(name, "SCREEN")))) {
        if ((((((iv & 0xFF) > 9) || (!t)) || (!t->set_screen_mode)) ||
             (t->set_screen_mode(t->ctx, iv) != 0)))
            vm_error(vm, ERR_FC);
        return true;
    }
    if (((!strcmp(name, "DISPPAGE")) || (!strcmp(name, "DISPLAYPAGE")))) {
        if ((t && t->set_display_page))
            t->set_display_page(t->ctx, iv);
        return true;
    }
    if ((!strcmp(name, "WRITEPAGE"))) {
        if ((t && t->set_write_page))
            t->set_write_page(t->ctx, iv);
        return true;
    }
    if ((!strcmp(name, "FBVISIBLE"))) {
        if ((t && t->set_fb_visible))
            t->set_fb_visible(t->ctx, on);
        return true;
    }
    if ((!strcmp(name, "TEXTVISIBLE"))) {
        if ((t && t->set_text_visible))
            t->set_text_visible(t->ctx, on);
        return true;
    }
    if (((!strcmp(name, "TEXTATTR")) || (!strcmp(name, "ATTR")))) {
        if ((t && t->set_text_attr))
            t->set_text_attr(t->ctx, (unsigned)iv);
        return true;
    }
    return false;
}

bool vm_machine_call(VM *vm, const char *name, const CallSpec *spec,
                     const ExecCtx *cx, Value *out) {
    Value args[16];
    int argc = ((spec ? spec->nargs : 0));
    if ((argc < 0))
        argc = 0;
    if ((argc > 16))
        argc = 16;
    for (int i = 0; (i < argc); (i++)) {
        const Value *v = arg_at(vm, spec, cx, i);
        args[i] = ((v ? (*v) : value_empty()));
    }
    Value tmp;
    if ((!out))
        out = (&tmp);
    if (machine_dispatch(vm, name, args, argc, out))
        return true;
    return machine_ext(vm, name, args, argc, out);
}
