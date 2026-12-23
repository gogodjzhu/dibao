#ifndef PAGE_CONTENT_H
#define PAGE_CONTENT_H
/* 内容页：LVGL 图像部件直读 PSRAM 帧 + banner + 三元评价/提交条 + 专注角标。 */
#include "content_svc.h"
#include "focus_svc.h"
#include "stock_snapshot.h"

#ifdef __cplusplus
extern "C" {
#endif

void page_content_build(void);
/* 同页原位更新：帧/条目变化时重建图像与 banner，其余仅刷新部件 */
void page_content_apply(const content_snapshot_t *content,
                        const stock_snapshot_t *market,
                        const focus_snapshot_t *focus);

#ifdef __cplusplus
}
#endif
#endif
