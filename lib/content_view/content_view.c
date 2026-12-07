#include "content_view.h"
#include "ui_animation.h"
#include "display_driver.h"
#include "board_config.h"
#include "jpeg_decoder.h"
#include "banner.h"
#include "stock_snapshot.h"

/* 转换时按 STOCK_SNAPSHOT_MAX 声明数组并交给 banner；上限必须保持一致 */
_Static_assert(STOCK_SNAPSHOT_MAX == BANNER_STOCK_MAX, "行情数量上限不一致");

static esp_err_t draw_row(void *context, int x, int y, uint16_t *pixels, int width)
{
    (void)context;
    banner_apply_row(pixels, y, x, width);
    return display_driver_write(x, y, width, 1, pixels);
}

/* 把内容协议和独立行情快照转换为 banner 排版模型；名称保留原文，
 * 显示时由 banner 按像素宽度裁剪。转换结果只在 banner_prepare() 期间
 * 使用，不保留 item / snapshot 内部指针。 */
static void build_banner(const content_item_t *item, const stock_snapshot_t *snapshot,
                         banner_content_t *content,
                         banner_stock_t stocks[STOCK_SNAPSHOT_MAX])
{
    uint8_t count = 0;
    if (snapshot) {
        count = snapshot->count > STOCK_SNAPSHOT_MAX ? STOCK_SNAPSHOT_MAX : snapshot->count;
        for (uint8_t i = 0; i < count; i++) {
            const stock_quote_t *quote = &snapshot->quotes[i];
            stocks[i].name      = quote->alias[0] ? quote->alias : quote->name;
            stocks[i].change_bp = quote->change_bp;
        }
    }

    *content = (banner_content_t){
        .time          = item->published_at,
        .title         = item->title,
        .stocks        = stocks,
        .stock_count   = count,
        .has_freshness = item->freshness_known,
        .age_sec       = item->age_sec,
        .open_count    = item->open_count,
    };
}

esp_err_t content_view_show(const content_item_t *item, const stock_snapshot_t *snapshot,
                            const http_blob_t *jpeg)
{
    banner_content_t content;
    banner_stock_t stocks[STOCK_SNAPSHOT_MAX];
    build_banner(item, snapshot, &content, stocks);

    ui_animation_prepare_image_mode();
    esp_err_t err = ESP_OK;
    if (jpeg->data) {
        banner_prepare(&content);
        err = jpeg_decoder_render(jpeg->data, jpeg->size, DISPLAY_WIDTH, DISPLAY_HEIGHT, draw_row, NULL);
        if (err == ESP_OK) {
            banner_begin_animation();
        } else {
            /* 解码失败：排版已就绪，铺纯色背景即可。二次排版会在低堆下
             * 重新光栅化全部字形，正是此前 stbtt 断言崩溃的触发点 */
            banner_paint_solid(0x203040);
        }
    } else {
        banner_show_solid(0x203040, &content);
    }
    ui_animation_update_progress(0);
    return err;
}

void content_view_tick(void)
{
    banner_tick();
    ui_animation_task();
}
