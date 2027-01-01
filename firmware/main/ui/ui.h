#pragma once
/* 板端中文 UI 入口。main 在 app_init() 成功后调用 ui_start()；函数不返回。 */

#ifdef __cplusplus
extern "C" {
#endif

/* 创建 UI 任务并运行事件循环（不返回）。 */
void ui_start(void);

#ifdef __cplusplus
}
#endif
