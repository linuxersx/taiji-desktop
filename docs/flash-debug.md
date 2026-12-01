# 闪屏问题排查记录（2026-11-29，已解决）

## 现象

进入太极后整个屏幕偶发**整帧变黑**一下，然后恢复。不固定间隔：有时连续几次，有时几分钟一次。

60Hz 时一帧黑持续 16.6ms，肉眼很清楚；120Hz 时 8.3ms，只像"闪一下"。

## 结论

**根因：命令还在驱动批处理队列里、缓冲就已经交给合成器了。**

`eglSwapBuffers` 之前挂的隐式 fence 覆盖不到尚未提交的工作，合成器于是偶尔采样到未渲染的画布。
修复是在 `SDL_GL_SwapWindow()` 之前加 **`glFlush()`**：只把命令提交给 GPU，不等执行，几乎零成本。

这也解释了所有观察：

| 观察 | 解释 |
|---|---|
| picker（KMSDRM 直出）不闪 | 没有跨进程缓冲交接 |
| Steam 大屏不闪 | 自有图形栈 / swapchain，不走这条路径 |
| 纯 EGL 最小客户端不闪 | 每帧工作量小，命令在 swap 前已被提交 |
| 只清屏 + swap 不闪 | fast-clear 不依赖这批未提交的绘制命令 |
| 2D 页 / 3D 页会闪 | 有真实绘制，命令可能滞留在队列里 |
| `glFinish` 能修 | 它顺带把所有命令刷出去并等完成 |
| `notile` / `noubwc` 能减轻 | 改变了提交/回写的时序与粒度 |

## 实测数据（内核 7.3.6，采样 400x400 中心区域）

| 同步方式 | 场景 | 时长 | 采样 | 黑帧 |
|---|---|---|---|---|
| 无 | 博物馆 | 240s | 5523 | 3 |
| 无 | 2D 设置页 | 360s | 9061 | 2 |
| 无 | 只清屏 + swap | 480s | 11193 | 0 |
| **glFlush** | 2D 设置页 | 360s | 9887 | 0 |
| **glFlush** | 博物馆 | 720s | 14502 | 0 |
| **glFlush**（默认构建） | 博物馆 | 480s | 11523 | 0 |
| glFinish | 博物馆 | 240s | 5653 | 0 |

## 实现

- `src/taiji-mum/render/pm_gpu_gles.cpp`、`pm_gpu_gl.cpp`：`SDL_GL_SwapWindow()` 前 `glFlush()`
- 用 `glFinish()` 也能修，但每帧清空整条流水线，120Hz 下代价明显，不采用

## 过程中排除的假设

后端（GL/GLES）、刷新率（60/120）、UBWC 压缩、direct scanout、辅助 layer-shell 客户端
（swaybar/OSD/OSK）、GPU 调频、应用自身渲染内容、面板/DSI 时序、`glFinish` 之外的各种同步策略。

注意：`glReadPixels` 式的"自检"会同步 GPU，**会把该问题掩盖**，不能用它来判断应用是否画了黑帧。

## 顺带发现的其它问题

1. 设置页「渲染后端」只改 `SDL_RENDER_DRIVER`，真正决定 3D 后端的是 `PM_GPU`，用户在设置里切换并不生效
2. `pm_gpu_gl.cpp` 的合成着色器多做了一次 `pow(c, 1/2.2)`（GL 路径整幅偏亮发灰），GLES 才是正确颜色
3. `backend_present()` 里环境变量拼写错误：读的是 `TAJI_FPS_CAP`
4. `backend_present()` 在同一帧可能被调用两次（`backend_poll()` 与主循环各一次），属于 swapchain 的异常用法，值得清理

## 仍未做的事

- 给 SDL/Mesa 报 issue：`eglSwapBuffers` 之前不 flush 命令队列。我们的 `glFlush` 是规避，不是根治
- 用 `glFenceSync` + 短暂等待替代 `glFlush`，可以额外保证"写完再交"，代价仍然很低

## 采样工具注意

`grim` 的 screencopy 在 120Hz 下会自己产生少量全黑帧（速率与截图次数相关），不要当作闪屏证据。
需要对比实验时，两组使用相同采样参数、看相对差异。
