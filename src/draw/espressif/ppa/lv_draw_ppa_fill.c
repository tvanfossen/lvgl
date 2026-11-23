/**
 * @file lv_draw_ppa_fill.c
 *
 */

#include "lv_draw_ppa_private.h"
#include "lv_draw_ppa.h"
#include "../../sw/lv_draw_sw.h"

#if LV_USE_PPA

/* Opaque fill of `blk` (buffer-relative, clipped) with the PPA fill engine. */
static void ppa_fill_area(lv_draw_ppa_unit_t * u, lv_draw_buf_t * draw_buf, const lv_area_t * blk,
                          lv_color_t color)
{
    ppa_fill_oper_config_t fill_cfg = {0};
    fill_cfg.fill_argb_color.val = lv_color_to_u32(color);
    fill_cfg.out.block_offset_x = blk->x1;
    fill_cfg.out.block_offset_y = blk->y1;
    fill_cfg.out.fill_cm        = lv_color_format_to_ppa_fill(draw_buf->header.cf);
    fill_cfg.fill_block_w       = lv_area_get_width(blk);
    fill_cfg.fill_block_h       = lv_area_get_height(blk);
    fill_cfg.out.buffer         = draw_buf->data;
    fill_cfg.out.buffer_size    = draw_buf->data_size;
    fill_cfg.out.pic_w          = draw_buf->header.w;
    fill_cfg.out.pic_h          = draw_buf->header.h;
    fill_cfg.mode               = PPA_TRANS_MODE_BLOCKING;

    esp_err_t ret = ppa_do_fill(u->fill_client, &fill_cfg);
    if(ret != ESP_OK) {
        LV_LOG_ERROR("PPA fill failed: %d", ret);
    }
}

/* greenwood: blend `color` at `opa` over `blk` (buffer-relative, clipped) with the PPA. The
 * foreground is A8 with both its alpha and its colour fixed, so its pixels are never used; the
 * destination buffer stands in as that (ignored) input. */
static void ppa_blend_color(lv_draw_ppa_unit_t * u, lv_draw_buf_t * buf, const lv_area_t * blk,
                            lv_color_t color, lv_opa_t opa)
{
    uint32_t stride_px = buf->header.stride / lv_color_format_get_size(buf->header.cf);
    int32_t w = lv_area_get_width(blk);
    int32_t h = lv_area_get_height(blk);
    ppa_blend_color_mode_t cm = lv_color_format_to_ppa_blend(buf->header.cf);
    ppa_blend_oper_config_t bl = {
        .in_bg = {
            .buffer = buf->data, .pic_w = stride_px, .pic_h = buf->header.h,
            .block_w = w, .block_h = h, .block_offset_x = blk->x1, .block_offset_y = blk->y1,
            .blend_cm = cm,
        },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val     = 0xFF,
        .in_fg = {
            .buffer = buf->data, .pic_w = w, .pic_h = h, .block_w = w, .block_h = h,
            .block_offset_x = 0, .block_offset_y = 0, .blend_cm = PPA_BLEND_COLOR_MODE_A8,
        },
        .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .fg_alpha_fix_val     = opa,
        .fg_fix_rgb_val       = { .b = color.blue, .g = color.green, .r = color.red },
        .out = {
            .buffer = buf->data, .buffer_size = buf->data_size, .pic_w = stride_px,
            .pic_h = buf->header.h, .block_offset_x = blk->x1, .block_offset_y = blk->y1,
            .blend_cm = cm,
        },
        .mode      = PPA_TRANS_MODE_BLOCKING,
        .user_data = u,
    };
    esp_err_t ret = ppa_do_blend(u->blend_client, &bl);
    if(ret != ESP_OK) {
        LV_LOG_WARN("PPA colour blend failed: %d", ret);
    }
}

/* greenwood: software-fill the rows `y1..y2` (absolute) of a rounded fill: its corners. */
static void sw_fill_rows(lv_draw_task_t * t, const lv_draw_fill_dsc_t * dsc, const lv_area_t * coords,
                         int32_t y1, int32_t y2)
{
    lv_area_t saved = t->clip_area;
    lv_area_t band = *coords;
    band.y1 = y1;
    band.y2 = y2;
    if(lv_area_intersect(&t->clip_area, &saved, &band)) {
        lv_draw_sw_fill(t, (lv_draw_fill_dsc_t *)dsc, coords);
    }
    t->clip_area = saved;
}

/* Fill: opaque square fills use the fill engine. greenwood: translucent and rounded fills too
 * (the weather panels; ~20 ms each per frame in software): the corner rows go to the software
 * renderer, the straight middle to the PPA (fill when opaque, blend when translucent). */
void lv_draw_ppa_fill(lv_draw_task_t * t, const lv_draw_fill_dsc_t * dsc,
                      const lv_area_t * coords)
{
    lv_draw_ppa_unit_t * u = (lv_draw_ppa_unit_t *)t->draw_unit;
    lv_draw_buf_t * draw_buf = t->target_layer->draw_buf;

    int32_t r = LV_MIN(dsc->radius, LV_MIN(lv_area_get_width(coords), lv_area_get_height(coords)) / 2);
    if(r > 0) {
        sw_fill_rows(t, dsc, coords, coords->y1, coords->y1 + r - 1);
        sw_fill_rows(t, dsc, coords, coords->y2 - r + 1, coords->y2);
    }

    lv_area_t mid = *coords;
    mid.y1 += r;
    mid.y2 -= r;
    lv_area_t blk;
    if(!lv_area_intersect(&blk, &mid, &t->clip_area)) return;
    lv_area_move(&blk, -t->target_layer->buf_area.x1, -t->target_layer->buf_area.y1);

    if(dsc->opa >= (lv_opa_t)LV_OPA_MAX) ppa_fill_area(u, draw_buf, &blk, dsc->color);
    else ppa_blend_color(u, draw_buf, &blk, dsc->color, dsc->opa);
}

#endif /* LV_USE_PPA */
