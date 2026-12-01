# 液态玻璃组件库

`src/main/ui_glass_components.{h,c}`

所有组件都用同一套材质：**背景模糊烘焙 + 半透明着色 + 1px 描边 +（可选）柔和投影**，颜色全部来自 `PAL` / `ThemeStyle`，不写死。

**焦点框不由组件绘制**：流动彩虹框由呈现层（GL/GLES shader）统一画，页面只需要在焦点变化时调用 `ui_report_focus_widget()` 上报控件。

## API

```c
#include "ui_glass_components.h"

/* 卡片 / 面板：圆角玻璃块 */
lv_obj_t *ui_comp_card(parent, x, y, w, h, radius);

/* 列表行：半透明圆角条（默认 10px），中性描边 */
lv_obj_t *ui_comp_row(parent, x, y, w, h, radius);

/* 胶囊：完全圆的 chip（分类、页签） */
lv_obj_t *ui_comp_pill(parent, x, y, w, h);

/* 圆形图标按钮 */
lv_obj_t *ui_comp_icon_button(parent, x, y, d, LV_SYMBOL_REFRESH, cb, user_data);

/* 分组标题：小字 + 发丝线 */
ui_comp_section(parent, "游戏", x, y, w);

/* 带外壳的整页：侧栏 + 顶栏 + 内容槽 + 底部操作条 */
ui_comp_page(app, "收藏", build_content);

/* 上报焦点（呈现层据此画流动边框） */
ui_report_focus_widget(row);

/* 手柄徽章：按识别到的手柄自动选 PS / Xbox / Switch 图标 */
lv_obj_t *b = ui_comp_pad_badge(parent, x, y, d, backend_controller_name(&app->backend));
```

## 新建一个页面

```c
static void build_my_page(App *app)
{
    UiLayout *L = &app->layout;
    int w = L->w;                 /* 内容槽尺寸（已扣除外壳与底部条） */

    ui_comp_section(app->ui.root, "示例", 6, 6, w - 12);

    lv_obj_t *card = ui_comp_card(app->ui.root, 6, 40, w - 12, 160, 18);
    ui_label(card, "内容", FONT_MD, PAL.text, 16, 16, w - 44, 26);

    for (int i = 0; i < 5; i++) {
        lv_obj_t *row = ui_comp_row(app->ui.root, 6, 214 + i * 60, w - 12, 52, 10);
        ui_label(row, "条目", FONT_MD, PAL.text, 14, 14, w - 40, 24);
        if (i == app->my_focus) ui_report_focus_widget(row);
    }
}

/* 注册：ui.c 的 switch 里 */
case SCREEN_MY_PAGE:
    ui_comp_page(app, "我的页面", build_my_page);
    break;
```

## 约定

| 项 | 规则 |
|---|---|
| 内边距 | 内容槽按 `shape.pad × √(面板宽×高) / 1080` 自动内缩（下限 6px，上限短边/6），页面内部不要再加外边距 |
| 行高 | 标准档 44–56px，紧凑档 34–44px |
| 圆角 | 卡片 16–20px，行 10px，胶囊 = 高/2 |
| 选中 | 只靠流动彩虹框，**不改底色、不改文字颜色、不加第二道描边** |
| 滚动 | 容器设 `LV_OBJ_FLAG_SCROLLABLE` + `LV_DIR_VER`，允许露出半行作为滚动提示 |
| 颜色 | 只用 `PAL.*`，不写 `0xFF...` 字面量 |
| 底栏 | 统一由 `ui_comp_bar_content()` 排版：左侧手柄徽章、提示文字、中间标题、右侧数量/主操作 |

## 现有页面用到的对应关系

| 位置 | 组件 |
|---|---|
| 设置 · 分类栏 / 详情面板 | `ui_comp_card` |
| 设置 · 右侧行 | `ui_comp_row` |
| 文件 · 内部栏 / 列表行 | `ui_comp_card` / `ui_comp_row` |
| 商店 · 分类栏 / 商品卡片 | `ui_comp_card` |
| 收藏 · 空状态面板 | `ui_comp_card` |
| 截图 · 图块 | `ui_comp_card` + `ui_image` |
| 文件 · 工具栏按钮 | `ui_comp_icon_button` |
| 分类 chip / 页签 | `ui_comp_pill` |

> 这些页面目前是各自手写的，视觉已经一致；后续改造时逐个替换成组件即可，不需要一次性重写。

## 手柄图标

底栏左侧的圆形徽章不再是固定 “PS”，而是按 `backend_controller_name()` 识别结果切换：

| 识别关键字 | 徽章 |
|---|---|
| xbox / microsoft | 绿色 Xbox 图标 |
| playstation / dualsense / dualshock / sony / ps4 / ps5 | 蓝色 PlayStation 图标 |
| nintendo / switch / joy-con / pro controller | 红色 Nintendo Switch 图标 |
| 其他 | 蓝灰通用手柄图标 |

图标文件：`assets/images/pad_ps.png`、`pad_xbox.png`、`pad_switch.png`（来自 Material Design Icons，Apache-2.0，白色图形 + 透明底，运行时缩放到徽章的 62%）。
