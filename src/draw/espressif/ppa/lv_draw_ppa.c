/**
 * @file lv_draw_ppa.c
 *
 */

/*********************
*      INCLUDES
*********************/

#include "lv_draw_ppa_private.h"
#include "lv_draw_ppa.h"

/* greenwood: smallest clipped area (px) worth a PPA transaction; below this the SW unit wins. */
#define PPA_MIN_AREA_PX (64 * 64)

#if LV_USE_PPA

/*********************
*      DEFINES
*********************/

#define DRAW_UNIT_ID_PPA         80
#define DRAW_UNIT_PPA_PREF_SCORE 70

/**********************
*  STATIC PROTOTYPES
**********************/

static int32_t ppa_evaluate(lv_draw_unit_t * draw_unit, lv_draw_task_t * task);
static int32_t ppa_dispatch(lv_draw_unit_t * draw_unit, lv_layer_t * layer);
static int32_t ppa_delete(lv_draw_unit_t * draw_unit);
static void  ppa_execute_drawing(lv_draw_ppa_unit_t * u);

/**********************
*   GLOBAL FUNCTIONS
**********************/

void lv_draw_ppa_init(void)
{
    esp_err_t res;
    ppa_client_config_t cfg = {0};

    /* Create draw unit */
    lv_draw_buf_ppa_init_handlers();
    lv_draw_ppa_unit_t * draw_ppa_unit = lv_draw_create_unit(sizeof(lv_draw_ppa_unit_t));
    draw_ppa_unit->base_unit.evaluate_cb = ppa_evaluate;
    draw_ppa_unit->base_unit.dispatch_cb  = ppa_dispatch;
    draw_ppa_unit->base_unit.delete_cb    = ppa_delete;
    draw_ppa_unit->base_unit.name         = "ESP_PPA";

    /* Register SRM client */
    cfg.oper_type = PPA_OPERATION_SRM;
    cfg.max_pending_trans_num = 1;
#if (LV_PPA_BURST_LENGTH == 128)
    cfg.data_burst_length = PPA_DATA_BURST_LENGTH_128;
#elif (LV_PPA_BURST_LENGTH == 64)
    cfg.data_burst_length = PPA_DATA_BURST_LENGTH_64;
#elif (LV_PPA_BURST_LENGTH == 32)
    cfg.data_burst_length = PPA_DATA_BURST_LENGTH_32;
#elif (LV_PPA_BURST_LENGTH == 16)
    cfg.data_burst_length = PPA_DATA_BURST_LENGTH_16;
#elif (LV_PPA_BURST_LENGTH == 8)
    cfg.data_burst_length = PPA_DATA_BURST_LENGTH_8;
#else
#error "Invalid burst length selection for PPA"
#endif

    res = ppa_register_client(&cfg, &draw_ppa_unit->srm_client);
    LV_ASSERT(res == ESP_OK);

    /* Register Fill client */
    cfg.oper_type = PPA_OPERATION_FILL;
    res = ppa_register_client(&cfg, &draw_ppa_unit->fill_client);
    LV_ASSERT(res == ESP_OK);

    /* Register Blend client */
    cfg.oper_type = PPA_OPERATION_BLEND;

    res = ppa_register_client(&cfg, &draw_ppa_unit->blend_client);
    LV_ASSERT(res == ESP_OK);
}

void lv_draw_ppa_deinit(void)
{
    /* No global deinit required */
}

/**********************
*   STATIC FUNCTIONS
**********************/
/* greenwood: true when the SRM scaler reproduces an LVGL scale (1/256 units) exactly. Its
 * fractional part has 1/16 resolution for ARGB/RGB output (IDF ppa_srm.c,
 * PPA_LL_SRM_SCALING_FRAG_MAX), so only multiples of 16 are exact. Any other scale came out
 * smaller than scaled_w x scaled_h: the blend read stale scratch in the unwritten right/bottom
 * margin (a garbled band along the clock-morph snapshot's edges, seen on device), and a zoom
 * could take only ~8 sizes between 1.0x and 0.5x. Inexact scales stay on the SW unit. */
static inline bool ppa_scale_exact(int32_t scale_x, int32_t scale_y)
{
    return (scale_x % 16) == 0 && (scale_y % 16) == 0;
}

/* greenwood: a scaled image is worth the PPA even for a small area: software scales it per
 * pixel with filtering (~8 ms for the few-hundred-pixel redraws around the radar's pulsing
 * home marker), while the PPA scales only the block under the area (lv_draw_ppa_img). */
static bool ppa_task_is_scaled_image(const lv_draw_task_t * t)
{
    if(t->type != LV_DRAW_TASK_TYPE_IMAGE) return false;
    const lv_draw_image_dsc_t * dsc = t->draw_dsc;
    return dsc->scale_x != LV_SCALE_NONE || dsc->scale_y != LV_SCALE_NONE;
}

static int32_t ppa_evaluate(lv_draw_unit_t * u, lv_draw_task_t * t)
{
    LV_UNUSED(u);
    const lv_draw_dsc_base_t * base = (lv_draw_dsc_base_t *)t->draw_dsc;

    if(!ppa_dest_cf_supported(base->layer->color_format)) return 0;

    /* greenwood: tiny ops stay on the SW unit. A PPA op is a blocking DMA transaction
     * (setup + completion wait + cache maintenance); for the ~10x10 px areas a particle
     * redraw produces, a CPU copy/fill of a few hundred pixels is cheaper. */
    /* greenwood: _real_area is what the task covers on screen; for a scaled image t->area is
     * its unscaled placement, so redraws outside the unscaled 512x300 corner of a x2 radar
     * overlay were refused here (and fell to software scaling, ~23 ms each). */
    lv_area_t clipped;
    if(!lv_area_intersect(&clipped, &t->_real_area, &t->clip_area)) return 0;
    if(lv_area_get_size(&clipped) < PPA_MIN_AREA_PX && !ppa_task_is_scaled_image(t)) return 0;

    switch(t->type) {
        case LV_DRAW_TASK_TYPE_FILL: {
                const lv_draw_fill_dsc_t * dsc = (lv_draw_fill_dsc_t *)t->draw_dsc;
                if(dsc->grad.dir != LV_GRAD_DIR_NONE) return 0;
                if(dsc->opa <= (lv_opa_t)LV_OPA_MIN) return 0;
                /* greenwood: rounded and translucent fills too (lv_draw_ppa_fill does the corner rows
                 * in software), as long as most of the fill is the straight middle. */
                int32_t fh = lv_area_get_height(&t->area);
                int32_t fr = LV_MIN(dsc->radius, LV_MIN(lv_area_get_width(&t->area), fh) / 2);
                if(fh <= 4 * fr) return 0;

                if(t->preference_score > DRAW_UNIT_PPA_PREF_SCORE) {
                    t->preference_score = DRAW_UNIT_PPA_PREF_SCORE;
                    t->preferred_draw_unit_id = DRAW_UNIT_ID_PPA;
                }
                return 1;
            }

#if LV_USE_PPA_IMG
        case LV_DRAW_TASK_TYPE_IMAGE: {
                lv_draw_image_dsc_t * dsc = t->draw_dsc;
                if(!(dsc->header.cf < LV_COLOR_FORMAT_PROPRIETARY_START
                     && dsc->clip_radius == 0
                     && dsc->bitmap_mask_src == NULL
                     && dsc->sup == NULL
                     && dsc->tile == 0
                     && dsc->blend_mode == LV_BLEND_MODE_NORMAL
                     && dsc->recolor_opa <= LV_OPA_MIN
                     && dsc->skew_y == 0
                     && dsc->skew_x == 0
                     && dsc->scale_x > 0
                     && dsc->scale_y > 0
                     && dsc->rotation == 0
                     && lv_image_src_get_type(dsc->src) == LV_IMAGE_SRC_VARIABLE
                     // RGB565/888 take the opaque copy path; straight ARGB8888/
                     // XRGB8888 take the alpha-blend path. ARGB8888_PREMULTIPLIED
                     // (the Lottie canvas) is intentionally excluded → stays SW.
                     && (dsc->header.cf == LV_COLOR_FORMAT_RGB888
                         || dsc->header.cf == LV_COLOR_FORMAT_RGB565
                         || dsc->header.cf == LV_COLOR_FORMAT_ARGB8888
                         || dsc->header.cf == LV_COLOR_FORMAT_XRGB8888)
                     && (dsc->base.layer->color_format == LV_COLOR_FORMAT_RGB888
                         || dsc->base.layer->color_format == LV_COLOR_FORMAT_RGB565))) {
                    return 0;
                }

                /* greenwood: ARGB/XRGB images at any opacity (both ARGB paths honour global
                 * opa); RGB565/888 images stay on the SW unit. Upstream required
                 * opa <= LV_OPA_MAX for every image, so opaque images (the clock-morph
                 * snapshot, ~140 ms/frame) never reached the PPA, and translucent RGB565 ones
                 * took a copy path that ignores opa. That copy path also corrupts narrow
                 * areas when given opaque images (vertical streaks over the clock background
                 * under snowfall, seen on device), so it is not used. */
                bool argb_src = dsc->header.cf == LV_COLOR_FORMAT_ARGB8888
                                || dsc->header.cf == LV_COLOR_FORMAT_XRGB8888;
                if(!argb_src) return 0;

                // Scaled images (the clock-morph snapshot) only via the SRM path,
                // and only for ARGB/XRGB that fits the scratch buffer. RGB565/888
                // stay unscaled (copy/blend). Routed by lv_draw_ppa_img.
                bool img_scaled = (dsc->scale_x != 256) || (dsc->scale_y != 256);
                if(img_scaled && !ppa_scale_exact(dsc->scale_x, dsc->scale_y)) return 0;
                if(img_scaled) {
                    if(!(dsc->header.cf == LV_COLOR_FORMAT_ARGB8888
                         || dsc->header.cf == LV_COLOR_FORMAT_XRGB8888)) {
                        return 0;
                    }
                    int64_t sw = ((int64_t)dsc->header.w * dsc->scale_x) / 256;
                    int64_t sh = ((int64_t)dsc->header.h * dsc->scale_y) / 256;
                    if(sw <= 0 || sh <= 0 || (size_t)(sw * sh * 4) > PPA_SCRATCH_SIZE) return 0;
                }

                if(t->preference_score > DRAW_UNIT_PPA_PREF_SCORE) {
                    t->preference_score = DRAW_UNIT_PPA_PREF_SCORE;
                    t->preferred_draw_unit_id = DRAW_UNIT_ID_PPA;
                }
                return 1;
            }

        case LV_DRAW_TASK_TYPE_LAYER: {
                /* Only the SCALED layer composite (the clock morph) is hardware
                 * accelerated here — that is the case the SW renderer chokes on.
                 * Unscaled / opacity-faded layers stay on the SW unit. */
                lv_draw_image_dsc_t * dsc = t->draw_dsc;
                lv_layer_t * src_layer = (lv_layer_t *)dsc->src;
                bool scaled = (dsc->scale_x != LV_SCALE_NONE) || (dsc->scale_y != LV_SCALE_NONE);
                if(!scaled || !ppa_scale_exact(dsc->scale_x, dsc->scale_y)) return 0;
                if(src_layer == NULL || src_layer->draw_buf == NULL) return 0;

                lv_color_format_t scf = src_layer->draw_buf->header.cf;
                if(!(dsc->clip_radius == 0
                     && dsc->bitmap_mask_src == NULL
                     && dsc->blend_mode == LV_BLEND_MODE_NORMAL
                     && dsc->recolor_opa <= LV_OPA_MIN
                     && dsc->opa >= (lv_opa_t)LV_OPA_MAX
                     && dsc->skew_x == 0
                     && dsc->skew_y == 0
                     && dsc->rotation == 0
                     && dsc->scale_x > 0
                     && dsc->scale_y > 0
                     && (scf == LV_COLOR_FORMAT_ARGB8888
                         || scf == LV_COLOR_FORMAT_XRGB8888
                         || scf == LV_COLOR_FORMAT_RGB565)
                     && (base->layer->color_format == LV_COLOR_FORMAT_RGB888
                         || base->layer->color_format == LV_COLOR_FORMAT_RGB565))) {
                    return 0;
                }

                /* Scaled output must fit the scratch buffer. */
                int64_t sw = ((int64_t)src_layer->draw_buf->header.w * dsc->scale_x) / LV_SCALE_NONE;
                int64_t sh = ((int64_t)src_layer->draw_buf->header.h * dsc->scale_y) / LV_SCALE_NONE;
                if(sw <= 0 || sh <= 0 || (size_t)(sw * sh * 4) > PPA_SCRATCH_SIZE) return 0;

                if(t->preference_score > DRAW_UNIT_PPA_PREF_SCORE) {
                    t->preference_score = DRAW_UNIT_PPA_PREF_SCORE;
                    t->preferred_draw_unit_id = DRAW_UNIT_ID_PPA;
                }
                return 1;
            }
#endif
        default:
            return 0;
    }
}

static int32_t ppa_dispatch(lv_draw_unit_t * draw_unit, lv_layer_t * layer)
{
    lv_draw_ppa_unit_t * u = (lv_draw_ppa_unit_t *)draw_unit;
    if(u->task_act) {
        return LV_DRAW_UNIT_IDLE;
    }

    lv_draw_task_t * t = lv_draw_get_available_task(layer, NULL, DRAW_UNIT_ID_PPA);
    if(!t || t->preferred_draw_unit_id != DRAW_UNIT_ID_PPA) return LV_DRAW_UNIT_IDLE;
    if(lv_draw_layer_alloc_buf(layer) == NULL) return LV_DRAW_UNIT_IDLE;

    t->state = LV_DRAW_TASK_STATE_IN_PROGRESS;
    u->task_act = t;
    u->task_act->draw_unit = draw_unit;

    ppa_execute_drawing(u);

    u->task_act->state = LV_DRAW_TASK_STATE_FINISHED;
    u->task_act = NULL;
    lv_draw_dispatch_request();

    return 1;
}

static int32_t ppa_delete(lv_draw_unit_t * draw_unit)
{
    lv_draw_ppa_unit_t * u = (lv_draw_ppa_unit_t *)draw_unit;
    ppa_unregister_client(u->srm_client);
    ppa_unregister_client(u->fill_client);
    ppa_unregister_client(u->blend_client);
    return 0;
}

static void ppa_execute_drawing(lv_draw_ppa_unit_t * u)
{
    lv_draw_task_t * t         = u->task_act;
    lv_layer_t * layer         = t->target_layer;
    lv_draw_buf_t * buf        = layer->draw_buf;
    lv_area_t area;

    /* greenwood: _real_area, the area the task covers on screen (a scaled image's t->area is
     * its unscaled placement): with t->area, parts of a scaled image were never drawn. */
    if(!lv_area_intersect(&area, &t->_real_area, &t->clip_area)) return;
    /* greenwood: the cache handler takes BUFFER-relative coords (task areas are absolute). */
    lv_area_t buf_rel = area;
    lv_area_move(&buf_rel, -layer->buf_area.x1, -layer->buf_area.y1);
    lv_draw_buf_invalidate_cache(buf, &buf_rel);

    switch(t->type) {
        case LV_DRAW_TASK_TYPE_FILL:
            /* greenwood: the full placement (lv_draw_ppa_fill clips): a rounded fill's corners
             * belong to its real edges, not to the edges of the region being redrawn. */
            lv_draw_ppa_fill(t, (lv_draw_fill_dsc_t *)t->draw_dsc, &t->area);
            lv_draw_buf_invalidate_cache(buf, &buf_rel);
            break;
        case LV_DRAW_TASK_TYPE_IMAGE:
            /* greenwood: the full (unclipped) placement, as lv_draw_sw_image gets; normal_helper
             * clips against t->clip_area. The clipped area made a scaled image that overhangs
             * the screen edge scale its clipped width: the clock morph lost its right side. */
            lv_draw_ppa_img(t, (lv_draw_image_dsc_t *)t->draw_dsc, &t->area);
            lv_draw_buf_invalidate_cache(buf, &buf_rel);
            break;
        case LV_DRAW_TASK_TYPE_LAYER:
            /* Pass the full (unclipped) layer placement; normal_helper clips
             * against t->clip_area itself, mirroring lv_draw_sw_layer. */
            lv_draw_ppa_layer(t, (lv_draw_image_dsc_t *)t->draw_dsc, &t->area);
            lv_draw_buf_invalidate_cache(buf, &buf_rel);
            break;
        default:
            break;
    }
}

#endif /*LV_USE_PPA*/
