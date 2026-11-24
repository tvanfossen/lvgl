/**
 * @file lv_draw_ppa_img.c
 *
 */

#include "lv_draw_ppa_private.h"
#include "lv_draw_ppa.h"

#if LV_USE_PPA

#include "../../lv_draw_image_private.h"
#include "../../lv_image_decoder_private.h"

static void lv_draw_img_ppa_core(lv_draw_task_t * t, const lv_draw_image_dsc_t * draw_dsc,
                                 const lv_image_decoder_dsc_t * decoder_dsc, lv_draw_image_sup_t * sup,
                                 const lv_area_t * img_coords, const lv_area_t * clipped_img_area);

static void lv_draw_img_ppa_scaled_core(lv_draw_task_t * t, const lv_draw_image_dsc_t * draw_dsc,
                                        const lv_image_decoder_dsc_t * decoder_dsc, lv_draw_image_sup_t * sup,
                                        const lv_area_t * img_coords, const lv_area_t * clipped_img_area);

static void lv_draw_img_ppa_argb_core(lv_draw_task_t * t, const lv_draw_image_dsc_t * draw_dsc,
                                      const lv_image_decoder_dsc_t * decoder_dsc, lv_draw_image_sup_t * sup,
                                      const lv_area_t * img_coords, const lv_area_t * clipped_img_area);

static inline bool cf_is_argb(lv_color_format_t cf)
{
    return cf == LV_COLOR_FORMAT_ARGB8888 || cf == LV_COLOR_FORMAT_XRGB8888;
}

void lv_draw_ppa_img(lv_draw_task_t * t, const lv_draw_image_dsc_t * dsc,
                     const lv_area_t * coords)
{
    if(dsc->opa <= (lv_opa_t)LV_OPA_MIN)
        return;
    bool scaled = (dsc->scale_x != LV_SCALE_NONE) || (dsc->scale_y != LV_SCALE_NONE);
    lv_draw_image_core_cb core;
    if(scaled)                          core = lv_draw_img_ppa_scaled_core;  /* SRM + blend */
    else if(cf_is_argb(dsc->header.cf)) core = lv_draw_img_ppa_argb_core;    /* alpha blend */
    else                                core = lv_draw_img_ppa_core;         /* opaque copy */
    lv_draw_image_normal_helper(t, dsc, coords, core, NULL);
}

void lv_draw_ppa_layer(lv_draw_task_t * t, const lv_draw_image_dsc_t * dsc,
                       const lv_area_t * coords)
{
    /* Mirror lv_draw_sw_layer: the source is the layer's draw_buf, not the layer. */
    lv_layer_t * layer_to_draw = (lv_layer_t *)dsc->src;
    if(layer_to_draw->draw_buf == NULL) return;
    if(dsc->opa <= (lv_opa_t)LV_OPA_MIN) return;

    lv_draw_image_dsc_t new_dsc = *dsc;
    new_dsc.src = layer_to_draw->draw_buf;

    bool scaled = (dsc->scale_x != LV_SCALE_NONE) || (dsc->scale_y != LV_SCALE_NONE);
    lv_draw_image_normal_helper(t, &new_dsc, coords,
                                scaled ? lv_draw_img_ppa_scaled_core : lv_draw_img_ppa_core, NULL);
}

static void lv_draw_img_ppa_core(lv_draw_task_t * t, const lv_draw_image_dsc_t * draw_dsc,
                                 const lv_image_decoder_dsc_t * decoder_dsc, lv_draw_image_sup_t * sup,
                                 const lv_area_t * img_coords, const lv_area_t * clipped_img_area)
{
    lv_layer_t * layer = t->target_layer;
    lv_draw_buf_t * draw_buf = layer->draw_buf;
    const lv_draw_buf_t * decoded = decoder_dsc->decoded;
    lv_draw_ppa_unit_t * u = (lv_draw_ppa_unit_t *)t->draw_unit;

    lv_area_t rel_clip_area;
    lv_area_copy(&rel_clip_area, clipped_img_area);
    lv_area_move(&rel_clip_area, -img_coords->x1, -img_coords->y1);

    lv_area_t rel_img_coords;
    lv_area_copy(&rel_img_coords, img_coords);
    lv_area_move(&rel_img_coords, -img_coords->x1, -img_coords->y1);

    lv_area_t src_area;
    if(!lv_area_intersect(&src_area, &rel_clip_area, &rel_img_coords))
        return;

    lv_area_t dest_area;
    lv_area_copy(&dest_area, clipped_img_area);
    lv_area_move(&dest_area, -t->target_layer->buf_area.x1, -t->target_layer->buf_area.y1);

    const uint8_t * src_buf = decoded->data;
    lv_color_format_t src_cf = draw_dsc->header.cf;
    lv_color_format_t dest_cf = draw_buf->header.cf;
    uint8_t * dest_buf = draw_buf->data;

    ppa_blend_oper_config_t cfg = {
        .in_bg = {
            .buffer          = (void *)src_buf,
            .pic_w           = draw_dsc->header.w,
            .pic_h           = draw_dsc->header.h,
            .block_w         = lv_area_get_width(clipped_img_area),
            .block_h         = lv_area_get_height(clipped_img_area),
            .block_offset_x  = src_area.x1,
            .block_offset_y  = src_area.y1,
            .blend_cm        = lv_color_format_to_ppa_blend(src_cf),
        },
        .bg_rgb_swap           = false,
        .bg_byte_swap          = false,
        .bg_alpha_update_mode  = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val      = 0xFF,
        .bg_ck_en              = false,
        .in_fg = {
            .buffer          = (void *)dest_buf,
            .pic_w           = draw_dsc->header.w,
            .pic_h           = draw_dsc->header.h,
            .block_w         = lv_area_get_width(clipped_img_area),
            .block_h         = lv_area_get_height(clipped_img_area),
            .block_offset_x  = src_area.x1,
            .block_offset_y  = src_area.y1,
            .blend_cm        = PPA_BLEND_COLOR_MODE_A8,
        },
        .fg_fix_rgb_val = {
            .r = 0,
            .g = 0,
            .b = 0,
        },
        .fg_rgb_swap           = false,
        .fg_byte_swap          = false,
        .fg_alpha_update_mode  = PPA_ALPHA_FIX_VALUE,
        .fg_alpha_fix_val      = 0,
        .fg_ck_en              = false,
        .out = {
            .buffer          = dest_buf,
            .buffer_size     = draw_buf->data_size,
            .pic_w           = draw_buf->header.w,
            .pic_h           = draw_buf->header.h,
            .block_offset_x  = dest_area.x1,
            .block_offset_y  = dest_area.y1,
            .blend_cm        = lv_color_format_to_ppa_blend(dest_cf),
        },
        .mode            = PPA_TRANS_MODE_BLOCKING,
        .user_data       = u,
    };

    esp_err_t ret = ppa_do_blend(u->blend_client, &cfg);
    if(ret != ESP_OK) {
        LV_LOG_WARN("PPA draw_img blend failed: %d", ret);
    }
}

/* Alpha-blend a straight ARGB8888 / XRGB8888 image over the destination,
 * honoring per-pixel alpha (transparency) and the descriptor's global opacity.
 * Unscaled. Used for the radar basemap (opaque) and precipitation overlay
 * (transparent + opa<COVER), which the SW renderer composited slowly. */
static void lv_draw_img_ppa_argb_core(lv_draw_task_t * t, const lv_draw_image_dsc_t * draw_dsc,
                                      const lv_image_decoder_dsc_t * decoder_dsc, lv_draw_image_sup_t * sup,
                                      const lv_area_t * img_coords, const lv_area_t * clipped_img_area)
{
    LV_UNUSED(sup);
    lv_layer_t * layer        = t->target_layer;
    lv_draw_buf_t * dest      = layer->draw_buf;
    const lv_draw_buf_t * src = decoder_dsc->decoded;
    lv_draw_ppa_unit_t * u    = (lv_draw_ppa_unit_t *)t->draw_unit;

    lv_color_format_t src_cf  = src->header.cf;
    lv_color_format_t dest_cf = dest->header.cf;
    uint32_t src_stride_px = src->header.stride / lv_color_format_get_size(src_cf);
    uint32_t dst_stride_px = dest->header.stride / lv_color_format_get_size(dest_cf);

    lv_area_t clip = *clipped_img_area;
    int32_t blk_w = lv_area_get_width(&clip);
    int32_t blk_h = lv_area_get_height(&clip);
    if(blk_w <= 0 || blk_h <= 0) return;

    int32_t fg_off_x  = clip.x1 - img_coords->x1;          /* into the source image */
    int32_t fg_off_y  = clip.y1 - img_coords->y1;
    int32_t dst_off_x = clip.x1 - layer->buf_area.x1;       /* into the target buffer */
    int32_t dst_off_y = clip.y1 - layer->buf_area.y1;
    if(fg_off_x < 0 || fg_off_y < 0) return;

    /* greenwood: cache maintenance, as the scaled path does. Without it the PPA read
     * destination pixels the CPU had drawn but not written back (the background under a
     * redrawn label), and the CPU later wrote stale cache lines over the PPA's output:
     * garbage in partially redrawn areas behind the clock text (seen on device). */
    lv_area_t dst_rel = clip;
    lv_area_move(&dst_rel, -layer->buf_area.x1, -layer->buf_area.y1);
    lv_draw_buf_flush_cache(dest, &dst_rel);

    ppa_blend_oper_config_t bl = {
        .in_bg = {
            .buffer         = dest->data,
            .pic_w          = dst_stride_px,
            .pic_h          = dest->header.h,
            .block_w        = blk_w,
            .block_h        = blk_h,
            .block_offset_x = dst_off_x,
            .block_offset_y = dst_off_y,
            .blend_cm       = lv_color_format_to_ppa_blend(dest_cf),
        },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val     = 0xFF,
        .in_fg = {
            .buffer         = (void *)src->data,
            .pic_w          = src_stride_px,
            .pic_h          = src->header.h,
            .block_w        = blk_w,
            .block_h        = blk_h,
            .block_offset_x = fg_off_x,
            .block_offset_y = fg_off_y,
            .blend_cm       = PPA_BLEND_COLOR_MODE_ARGB8888,
        },
        .out = {
            .buffer         = dest->data,
            .buffer_size    = dest->data_size,
            .pic_w          = dst_stride_px,
            .pic_h          = dest->header.h,
            .block_offset_x = dst_off_x,
            .block_offset_y = dst_off_y,
            .blend_cm       = lv_color_format_to_ppa_blend(dest_cf),
        },
        .mode      = PPA_TRANS_MODE_BLOCKING,
        .user_data = u,
    };

    /* Foreground alpha:
     *  - XRGB8888: no real alpha → force opaque (or the global opa value).
     *  - ARGB8888 opaque: use the per-pixel alpha as-is.
     *  - ARGB8888 with global opa<COVER: scale the per-pixel alpha. */
    if(src_cf == LV_COLOR_FORMAT_XRGB8888) {
        bl.fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE;
        bl.fg_alpha_fix_val     = (draw_dsc->opa >= (lv_opa_t)LV_OPA_COVER) ? 0xFF : draw_dsc->opa;
    }
    else if(draw_dsc->opa >= (lv_opa_t)LV_OPA_COVER) {
        bl.fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE;
    }
    else {
        bl.fg_alpha_update_mode = PPA_ALPHA_SCALE;
        bl.fg_alpha_scale_ratio = (float)draw_dsc->opa / 255.0f;
    }

    esp_err_t ret = ppa_do_blend(u->blend_client, &bl);
    if(ret != ESP_OK) LV_LOG_WARN("PPA argb blend failed: %d", ret);
    lv_draw_buf_invalidate_cache(dest, &dst_rel);   /* drop stale lines over the PPA output */
}

/* greenwood: the source columns/rows [*s0, *s1] that cover scaled-output range [o0, o1]
 * (pixels of the whole scaled image), with a 1 px filter margin, the start aligned to 16:
 * the PPA scales in 1/16 steps, so s0 * scale is a whole output pixel and the block's
 * output lands on exactly the pixels the whole-image scale produces. Returns s0 * scale. */
static int32_t ppa_src_span(int32_t o0, int32_t o1, int32_t scale, int32_t src_len,
                            int32_t * s0, int32_t * s1)
{
    int32_t a = (int32_t)(((int64_t)o0 * LV_SCALE_NONE) / scale) - 1;
    int32_t b = (int32_t)((((int64_t)(o1 + 1) * LV_SCALE_NONE) + scale - 1) / scale) + 1;
    a = LV_MAX(0, a) & ~15;
    *s0 = a;
    *s1 = LV_MIN(src_len - 1, b);
    return (int32_t)(((int64_t)a * scale) / LV_SCALE_NONE);
}

/* Two-pass hardware composite of a scaled image/layer:
 *   pass 1  SRM:    src block under the redrawn area --scale--> scratch (ARGB8888)
 *   pass 2  BLEND:  scratch (fg) over dest region (bg) --> dest
 * SRM cannot blend over a background, so the scale and the alpha-composite are
 * separate PPA transactions. Only rotation==0 is handled here (eval enforces).
 * greenwood: pass 1 scaled the WHOLE source for every task, so a 420x180 redraw over a
 * full-screen x2 radar overlay scaled 512x300 -> 1024x600 (~32 ms); it now scales only the
 * block that covers the task's clip area. */
static void lv_draw_img_ppa_scaled_core(lv_draw_task_t * t, const lv_draw_image_dsc_t * draw_dsc,
                                        const lv_image_decoder_dsc_t * decoder_dsc, lv_draw_image_sup_t * sup,
                                        const lv_area_t * img_coords, const lv_area_t * clipped_img_area)
{
    LV_UNUSED(sup);
    lv_layer_t * layer       = t->target_layer;
    lv_draw_buf_t * dest      = layer->draw_buf;
    const lv_draw_buf_t * src = decoder_dsc->decoded;
    lv_draw_ppa_unit_t * u    = (lv_draw_ppa_unit_t *)t->draw_unit;

    if(u->buf == NULL) {
        u->buf = heap_caps_aligned_alloc(CONFIG_LV_DRAW_BUF_ALIGN, PPA_SCRATCH_SIZE,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if(u->buf == NULL) {
            LV_LOG_WARN("PPA scaled: scratch alloc (%u B) failed", (unsigned)PPA_SCRATCH_SIZE);
            return;
        }
    }

    lv_color_format_t src_cf  = src->header.cf;
    lv_color_format_t dest_cf = dest->header.cf;
    int32_t src_w   = src->header.w;
    int32_t src_h   = src->header.h;
    uint32_t src_stride_px  = src->header.stride / lv_color_format_get_size(src_cf);
    uint32_t dst_stride_px  = dest->header.stride / lv_color_format_get_size(dest_cf);

    /* Full scaled output dimensions (LV_SCALE_NONE == 256 == 1.0x). */
    int32_t scaled_w = (int32_t)(((int64_t)src_w * draw_dsc->scale_x) / LV_SCALE_NONE);
    int32_t scaled_h = (int32_t)(((int64_t)src_h * draw_dsc->scale_y) / LV_SCALE_NONE);
    if(scaled_w <= 0 || scaled_h <= 0) return;
    if((size_t)scaled_w * scaled_h * 4 > PPA_SCRATCH_SIZE) {
        LV_LOG_WARN("PPA scaled: %" LV_PRId32 "x%" LV_PRId32 " exceeds scratch", scaled_w, scaled_h);
        return;
    }

    /* On-screen top-left of the scaled image (honor pivot; rotation==0). */
    lv_area_t tf;
    lv_image_buf_get_transformed_area(&tf, src_w, src_h, 0,
                                      (uint16_t)draw_dsc->scale_x, (uint16_t)draw_dsc->scale_y,
                                      &draw_dsc->pivot);
    int32_t tf_x1 = img_coords->x1 + tf.x1;
    int32_t tf_y1 = img_coords->y1 + tf.y1;

    /* The part of the scaled image this task redraws, and the source block behind it. */
    lv_area_t clip = *clipped_img_area;
    int32_t ox0 = LV_MAX(0, clip.x1 - tf_x1), ox1 = LV_MIN(scaled_w - 1, clip.x2 - tf_x1);
    int32_t oy0 = LV_MAX(0, clip.y1 - tf_y1), oy1 = LV_MIN(scaled_h - 1, clip.y2 - tf_y1);
    if(ox1 < ox0 || oy1 < oy0) return;
    int32_t sx0, sx1, sy0, sy1;
    int32_t bx = ppa_src_span(ox0, ox1, draw_dsc->scale_x, src_w, &sx0, &sx1);
    int32_t by = ppa_src_span(oy0, oy1, draw_dsc->scale_y, src_h, &sy0, &sy1);
    int32_t blk_src_w = sx1 - sx0 + 1, blk_src_h = sy1 - sy0 + 1;
    int32_t out_w = (int32_t)(((int64_t)blk_src_w * draw_dsc->scale_x) / LV_SCALE_NONE);
    int32_t out_h = (int32_t)(((int64_t)blk_src_h * draw_dsc->scale_y) / LV_SCALE_NONE);
    if(out_w <= 0 || out_h <= 0) return;

    /* ---- Pass 1: SRM scale the source block -> scratch (ARGB8888) ---- */
    lv_draw_buf_flush_cache(src, NULL);   /* CPU-rendered source -> writeback for PPA DMA */

    ppa_srm_oper_config_t srm = {
        .in = {
            .buffer         = (void *)src->data,
            .pic_w          = src_stride_px,
            .pic_h          = src_h,
            .block_w        = blk_src_w,
            .block_h        = blk_src_h,
            .block_offset_x = sx0,
            .block_offset_y = sy0,
            .srm_cm         = lv_color_format_to_ppa_srm(src_cf),
        },
        .out = {
            .buffer         = u->buf,
            .buffer_size    = PPA_SCRATCH_SIZE,
            .pic_w          = out_w,
            .pic_h          = out_h,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm         = PPA_SRM_COLOR_MODE_ARGB8888,
        },
        .rotation_angle   = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x          = (float)draw_dsc->scale_x / (float)LV_SCALE_NONE,
        .scale_y          = (float)draw_dsc->scale_y / (float)LV_SCALE_NONE,
        .mirror_x         = false,
        .mirror_y         = false,
        .rgb_swap         = false,
        .byte_swap        = false,
        .alpha_update_mode = PPA_ALPHA_NO_CHANGE,
        .mode             = PPA_TRANS_MODE_BLOCKING,
        .user_data        = u,
    };
    esp_err_t ret = ppa_do_scale_rotate_mirror(u->srm_client, &srm);
    if(ret != ESP_OK) {
        LV_LOG_WARN("PPA SRM scale failed: %d (%" LV_PRId32 "x%" LV_PRId32 " ->%" LV_PRId32 "x%" LV_PRId32 ")",
                    ret, src_w, src_h, scaled_w, scaled_h);
        return;
    }

    /* ---- Pass 2: blend scratch (fg, ARGB8888) over dest (bg) ---- */
    int32_t fg_off_x = ox0 - bx;   /* into the scaled block */
    int32_t fg_off_y = oy0 - by;
    int32_t blk_w = LV_MIN(ox1 - ox0 + 1, out_w - fg_off_x);
    int32_t blk_h = LV_MIN(oy1 - oy0 + 1, out_h - fg_off_y);
    if(fg_off_x < 0 || fg_off_y < 0 || blk_w <= 0 || blk_h <= 0) return;

    int32_t dst_off_x = tf_x1 + ox0 - layer->buf_area.x1;
    int32_t dst_off_y = tf_y1 + oy0 - layer->buf_area.y1;

    lv_area_t clip_rel = clip;              /* greenwood: the handler takes buffer-relative coords */
    lv_area_move(&clip_rel, -layer->buf_area.x1, -layer->buf_area.y1);
    lv_draw_buf_flush_cache(dest, &clip_rel);   /* bg pixels -> writeback for PPA DMA read */

    ppa_blend_oper_config_t bl = {
        .in_bg = {
            .buffer         = dest->data,
            .pic_w          = dst_stride_px,
            .pic_h          = dest->header.h,
            .block_w        = blk_w,
            .block_h        = blk_h,
            .block_offset_x = dst_off_x,
            .block_offset_y = dst_off_y,
            .blend_cm       = lv_color_format_to_ppa_blend(dest_cf),
        },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val     = 0xFF,
        .in_fg = {
            .buffer         = u->buf,
            .pic_w          = out_w,
            .pic_h          = out_h,
            .block_w        = blk_w,
            .block_h        = blk_h,
            .block_offset_x = fg_off_x,
            .block_offset_y = fg_off_y,
            .blend_cm       = PPA_BLEND_COLOR_MODE_ARGB8888,
        },
        .fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE,
        .out = {
            .buffer         = dest->data,
            .buffer_size    = dest->data_size,
            .pic_w          = dst_stride_px,
            .pic_h          = dest->header.h,
            .block_offset_x = dst_off_x,
            .block_offset_y = dst_off_y,
            .blend_cm       = lv_color_format_to_ppa_blend(dest_cf),
        },
        .mode      = PPA_TRANS_MODE_BLOCKING,
        .user_data = u,
    };

    /* Global opacity (a fading scaled image, e.g. the clock-morph crossfade): scale the
     * per-pixel alpha. NO_CHANGE ignored it, so a fading scaled image drew fully opaque
     * until it vanished. */
    if(draw_dsc->opa < (lv_opa_t)LV_OPA_COVER) {
        bl.fg_alpha_update_mode = PPA_ALPHA_SCALE;
        bl.fg_alpha_scale_ratio = (float)draw_dsc->opa / 255.0f;
    }
    ret = ppa_do_blend(u->blend_client, &bl);
    if(ret != ESP_OK) {
        LV_LOG_WARN("PPA scaled blend failed: %d", ret);
        return;
    }

    /* Invalidate the cache for the ACTUAL written region. When upscaling, this
     * region is larger than the caller's t->area-based invalidation, so the
     * extra scaled pixels (written by PPA DMA) would otherwise be read stale by
     * the CPU/flush → torn/garbage output. */
    lv_area_t written_rel = *clipped_img_area;   /* greenwood: handler takes buffer-relative coords */
    lv_area_move(&written_rel, -layer->buf_area.x1, -layer->buf_area.y1);
    lv_draw_buf_invalidate_cache(dest, &written_rel);
}

#endif /* LV_USE_PPA */
