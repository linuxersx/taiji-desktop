# 渲染与呈现管线

本文说明太极每帧是怎么画出来、怎么交给合成器的，以及**维护这条管线时不能破坏的几个约束**。

相关文件：

```
src/common/backend.c             窗口 / GL 上下文 / LVGL 显示 / 输入 / 每帧提交
src/taiji-mum/taiji_mum.cpp      3D 舞台入口（present / update / resize）
src/taiji-mum/render/pm_stage.cpp         场景构建（不同页面走不同分支）
src/taiji-mum/render/pm_gpu_gles.cpp      OpenGL ES 后端（默认）
src/taiji-mum/render/pm_gpu_gl.cpp        桌面 OpenGL 后端（回退）
src/taiji-mum/render/pm_gpu_vk.cpp        Vulkan 后端（实验）
```

## 1. 职责划分

| 层 | 负责 | 不负责 |
|---|---|---|
| SDL | 窗口、GL 上下文、输入、`SwapWindow` | 不参与任何 2D/3D 绘制 |
| LVGL | 全部 UI 控件，渲染进 `b->framebuffer`（ARGB8888，DIRECT 模式） | 不知道 3D 的存在 |
| taiji-mum | 3D 场景、bloom、把 LVGL 画布合成上去 | 不创建窗口、不读输入 |

LVGL 的画布是一块普通内存（`b->framebuffer`），每帧作为一张纹理上传给 GPU，
再由合成着色器叠在 3D 场景上。屏幕背景由 LVGL 的透明根对象决定，3D 从下面透出来。

## 2. 每帧流程

```
app 主循环
 ├─ backend_poll()          事件、手柄、导航（导航时可能提前 present 一次）
 ├─ lv_timer_handler()      LVGL 定时器
 ├─ lv_refr_now()           LVGL 重绘脏区 → flush_cb 累积脏矩形
 ├─ ui_tick()               页面状态机
 └─ backend_present()
      ├─ 计算脏矩形（union）或整帧
      ├─ taiji_mum_update(dt)          推进 3D 动画
      ├─ taiji_mum_present_region()
      │    ├─ gpu->set_overlay_region()   只上传脏矩形
      │    └─ stage.render() → build_scene()
      │         ├─ picker 分支    3D 选卡
      │         ├─ !enabled_ 分支  纯 2D 页：清屏 + 跳过 bloom
      │         └─ 博物馆分支      完整场景 + 反射 + bloom
      └─ end_frame()
           ├─ 可选 side_dim（菜单右侧压暗）
           ├─ bloom：亮部提取 + 双向模糊（2D 页跳过）
           ├─ 合成：场景 + bloom + LVGL 叠加
           ├─ 输出：无缩放无淡入时直接写窗口缓冲，否则写 final FBO 再拷贝
           ├─ glFlush()          ← 见第 3 节，不能删
           └─ SDL_GL_SwapWindow()
```

## 3. 同步契约（重要）

**`SDL_GL_SwapWindow()` 之前必须有 `glFlush()`。**

原因：驱动会把 GL 命令攒在批处理队列里。如果缓冲在命令真正提交给 GPU 之前就交给了合成器，
挂在 dma-buf 上的隐式 fence 覆盖不到这批工作，合成器就会**偶尔采样到还没渲染的画布**，
表现为整屏黑一帧。这个现象很稀疏（每分钟 0.3–0.75 次），但和刷新率、后端、压缩格式都无关。

- `glFlush()`：只提交，不等 GPU，流水线保持异步 —— **当前实现**
- `glFinish()`：也能修，但每帧清空整条流水线，120Hz 下代价明显 —— 不采用

修改这一段之前，先读 `docs/flash-debug.md` 的实测数据。

## 4. 性能设计

| 机制 | 说明 |
|---|---|
| 脏矩形上传 | `flush_cb` 累积 LVGL 的脏区并集，只 `glTexSubImage2D` 这块。静止页面每帧上传的是 0 字节 |
| 2D 页跳过 bloom | `build_scene` 在 `!enabled_` 时 `set_flags(0, 0)`，`end_frame` 跳过亮部+两趟模糊，改绑 1×1 黑纹理 |
| 合成直写窗口 | 渲染分辨率 100% 且无淡入时，合成直接写默认帧缓冲，省掉一次全屏拷贝 |
| 固定出帧节奏 | 每轮循环提交一次。**不要改成"只在变化时提交"**：稀疏提交会让 120Hz 合成器调度错乱，画面会乱跳 |
| 渲染分辨率 | 只改变 3D 渲染目标尺寸（整帧一起变糊），UI 布局仍按全尺寸 |

实测（静止设置页、120Hz）：整帧上传 + 每帧 bloom 时约 49% CPU，优化后约 25%；
限制到 60fps 提交时约 5%。

## 5. 调试

| 环境变量 | 作用 |
|---|---|
| `PM_GPU=gl\|gles\|vulkan` | 强制 3D 后端（**这才是真正的后端开关**，设置页的「渲染后端」只影响 SDL_RENDER_DRIVER） |
| `TAIJI_ASSETS` | 资源目录（默认跟随安装前缀） |
| `TAIJI_MUM_DATA` | 博物馆数据目录 |
| `TAIJI_START_SCREEN` | 启动页（`settings` / `apps` / `games` …） |
| `SDL_VIDEODRIVER` | `wayland` / `x11` / `kmsdrm` |

测量时的两个坑：

1. **`glReadPixels` 会同步 GPU**，用它做"黑帧自检"会把同步问题掩盖掉，得到的结论不可信
2. **`grim` 的 screencopy 在 120Hz 下会自己产生少量全黑帧**（速率与截图次数相关），
   不能直接当闪屏证据；做对照实验时要两组用相同采样参数、看相对差异

## 6. 已知问题

1. 设置页「渲染后端」切换的是 `SDL_RENDER_DRIVER`，**不会改变 3D 后端**（真正的开关是 `PM_GPU`）
2. `backend_present()` 里的帧率上限环境变量拼写错误：读的是 `TAJI_FPS_CAP`
3. 桌面 GL 后端的合成着色器多做了一次 `pow(c, 1/2.2)`，整幅偏亮发灰；GLES 的颜色才是正确的
4. `backend_present()` 在同一帧可能被调用两次（`backend_poll()` 与主循环各一次），
   对 swapchain 属于异常用法，建议改成只在主循环提交
