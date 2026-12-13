# Acuens / ui

[English](README.md)

一个从零写成的纯 C99 矢量微 UI：自研 TrueType 光栅器、自研 SIMD 软件渲染器、自研窗口壳。
它是 Acuens 桌面工具（进程管理器、图像浏览器、阅读器）的统一 UI 底座。

- **冻结的 5 原语。** 控件每帧只产出一份扁平的指令流：`CLIP`（裁剪）、`RECT`（SDF 抗锯齿圆角矩形与 1px 描边）、
  `PATH`（抗锯齿折线与多边形）、`GLYPH`（从 A8 图集贴字形）、`IMAGE`（RGBA8 图像，缩放、圆角、色调）。
  现在由 CPU 后端绘制，将来可以由 GPU 后端绘制同一份指令流（见[架构文档](docs/ARCHITECTURE.md)）。
- **自己的字体引擎，零字节内嵌字体。** 直接内存映射系统里的 `.ttf` / `.ttc` 并在本库中解析
  （cmap 4 与 12、简单与复合字形、按索引或按家族名选择集合中的子字体），
  用解析面积覆盖率光栅化进有界图集（1–4 MiB，按带 LRU 淘汰）。优先霞鹜文楷；
  回退到 Segoe UI 与微软雅黑、DejaVu、SF 与 Menlo。每一次读取都做越界检查，畸形字体只会干净地失败。
- **纯矢量彩色 Emoji。** 支持 COLR（v0，以及每个 v1 字体都保留的 v0 记录）配合 CPAL：一个 Emoji 由若干图层组成，
  每层都是普通轮廓，用调色板颜色或文字颜色绘制，走同一个图集与 `GLYPH` 指令（大字号走 `PATH`）——
  Windows 上是 Segoe UI Emoji，装了 Twemoji 的系统同样可用。U+FE0F 要求彩色，U+FE0E 要求单色文字；
  变体选择符与零宽连接符不占宽度。每个字体栈（5 个字体）的最后一位留给彩色字体。
- **多行富文本。** `aui_text_wrap` 与 `aui_text_measure` 共用同一套排版：遇 `\n` 换行，在给定宽度内于中日韩字符、
  Emoji 与单词之间自动折行（拉丁单词保持完整，除非单词本身就比行宽更宽），避头尾：闭合标点不落行首，开启标点不留行尾。
  加上 `AUI_TEXT_RICH` 后支持 `**加粗**`（光学加粗）、`==高亮==`（文字后方的胶囊底色，跨行时每行各画一个完整胶囊）
  与 `` `代码` ``（等宽字体配胶囊底色），支持 `\*` `\=` `` \` `` `\\` 转义；未闭合的标记按原文显示。
- **快且省。** 标量参考实现、SSE2、运行时选择的 AVX2（绝不全局 `-mavx2`）与 NEON，逐位一致。
  基于瓦片哈希的脏矩形：未变化的帧不光栅、不贴图，静止窗口不占 CPU。
- **为工具而生的控件。** 顶栏与分段标签、按钮（主要、次要、轻量、危险；悬停、按下、禁用、键盘焦点框）、
  徽标、10 万行以上的虚拟表格（可排序表头、可拖拽列宽、树形行、平滑滚动、可拖拽滚动条、键盘导航、右键菜单）、
  单行文本框（按码位编辑 UTF-8、选区、剪贴板、输入法组合态，候选框贴在光标下方）、实时折线图、
  图像视口（以指针为中心 10%–1600% 缩放、mip 层级、棋盘格底纹）、
  弹出菜单（危险项与禁用项、右对齐的快捷键提示、键盘操作）、
  悬停提示 Tooltip（延迟出现但不轮询：只唤醒一次，显示后指针静止时零 CPU；相邻控件间连续滑过时更快出现；
  始终留在窗口内；支持快捷键提示）、文件拖放。
- **自绘的矢量图标与鼠标指针。** 纯 C99 的 SVG 路径引擎（`M L H V C S Q T A Z`，绝对与相对坐标，
  紧凑数字与单字符圆弧标志；曲线与圆弧展平误差小于 0.1 像素；畸形数据只会让路径在出错处结束）
  在 24 单位网格上绘制 61 个原创图标（`aui_icon`、`aui_icon_name`），也能绘制任意自定义路径（`aui_svg_path`）。
  同一引擎还绘制 12 种鼠标指针——箭头、文本 I 形、手形、移动、四个方向的缩放、十字准星、禁止、
  后台忙碌与等待——深色主体配细白外边，下衬柔和投影（三遍盒式模糊，不用 `libm`），按窗口缩放倍数为暖纸或墨黑主题光栅化，
  再交给系统作为真正的硬件指针（Win32 alpha 指针、X11 RENDER ARGB 指针、`NSCursor`）。10 种静态指针的轮廓取自
  mocu-xcursor 指针主题（CC0 1.0，公有领域）。忙碌与等待指针是一条渐隐的陶土色彗尾，
  共 48 帧，按墙钟锁定每秒 60 帧，转动时窗口不重绘任何一帧；这些帧只在第一次显示时才生成。
  用 `aui_set_cursor` 选择指针；设置 `aui_app.system_cursors = 1` 则保留系统指针。
- **整个窗口都由 UI 自绘。** 三端都没有系统菜单，默认也没有系统窗框：弹出菜单、悬停提示、1 像素窗口外边框、
  标题栏及其最小化、最大化、关闭按钮，全部用同样的五种原语绘制。应用标出自己的标题栏
  （`aui_window_drag_rect`），平台壳通过 `aui_window_hit` 查询指针位置，因此拖动窗口、四边四角缩放、
  双击最大化和贴边吸附仍由系统原生处理。设置 `aui_app.decorated = 1` 可恢复系统窗框。
- **极薄的平台壳，只用系统库。** Win32（Per-Monitor DPI v2、`WS_OVERLAPPEDWINDOW` 配合
  `WM_NCCALCSIZE` / `WM_NCHITTEST`、DWM 阴影与 Windows 11 圆角、输入法）；
  Linux 用 C99 直接说 X11 线协议（`_MOTIF_WM_HINTS`、`_NET_WM_MOVERESIZE`、`_NET_WM_STATE`；
  程序只链接 `libc.so.6`，没有 libX11、没有 libm）；macOS 用 Cocoa 与 CoreGraphics
  （Retina、全尺寸内容视图上的透明标题栏、系统原生的窗口拖动）。
- **Acuens 视觉。** 暖纸与墨黑两套主题；正文、界面与数字使用霞鹜文楷（等宽数字对齐），
  等宽字体只用于技术读数。

## 构建

```sh
./build.sh              # Demo、测试、审计
./build.sh demo         # build/aui_demo（Windows 上是 build/aui_demo.exe）
./build.sh test         # 单元测试、畸形字体、快照；Linux 上还有 ASan + UBSan 与 X11 线协议
./build.sh demo-bench   # 性能基准
./build.sh snapshot     # build/snapshots/*.png
./build.sh audit        # 体积、依赖库、加固、源码规则、工作流、隐私
```

需要 C99 编译器：Linux 与 macOS 上用 gcc 或 clang，Windows 上用 MSYS2 或 Git Bash 里的 MinGW-w64 gcc 或 clang（UCRT）。
测试与审计需要 Python 3.8+（只用标准库）。`build.sh` 兼容 Bash 3.2（macOS）到 5.x。

## 演示程序

`build/aui_demo` 是一个小于 256 KB 的单文件便携程序：

- 不带参数：打开窗口，四个标签页——总览与表格（实时折线图、可过滤 10 万个进程的搜索框、树形表格、
  带危险项与快捷键提示的右键菜单、拖放文件）、自研字体排版（11–32 px 字号、等宽数字、一段自动换行的富文本及其测量尺寸、
  一行彩色 Emoji、已找到的字体与图集）、
  图像视口、图标与指针（61 个图标，悬停提示显示各自的名字；12 种指针各占一张卡片，指针移上去即换成该指针）；
  另有主题开关，以及用红框标出重绘区域的开关；顶栏就是窗口的标题栏，带有自绘的最小化、最大化、关闭按钮；
- `--snapshot 目录`：不开窗口渲染 8 张 PNG（`demo-light.png`、`demo-dark.png`、`demo-type.png`、
  `demo-image.png`、表格右键菜单 `demo-menu.png`、标题栏按钮悬停提示 `demo-tooltip.png`，以及两种主题下的图标与指针页
  `demo-icons.png` 和 `demo-icons-dark.png`，逻辑 1280 × 800，1.5 倍）；
- `--bench`：1920 × 1080 的 10 万行表格整帧、一次脏矩形刷新、1000 个不同汉字的冷光栅与图集贴图吞吐、
  SIMD 与标量参考实现的逐像素对比；
- `--selftest`：内置自检；另有 `--font 文件`、`--mono 文件`、`--scale 倍数`、`--tab 序号`、`--dark`、`--frames 帧数`。

## 用法

```c
#include "acuens_ui.h"

static void frame(aui_ctx *ctx, void *user) {
    aui_vec2 size = aui_size(ctx);
    aui_rect all = {0, 0, size.x, size.y}, bar = aui_cut_top(&all, 52);
    aui_draw_rect(ctx, all, 0, aui_theme_get(ctx)->page, 0, 0);
    aui_text_box(ctx, aui_inset(bar, 16, 0), "你好，Acuens", 17, aui_theme_get(ctx)->ink, 0);
    if (aui_button(ctx, (aui_rect){16, 70, 120, 32}, "深色", AUI_BTN_PRIMARY, 0))
        aui_theme_set_dark(ctx, !aui_theme_get(ctx)->dark);
    (void)user;
}

int main(int argc, char **argv) {
    aui_ctx *ctx = aui_create();
    aui_app app = {"Hello", 640, 400, NULL, frame, NULL, 0};
    aui_main_args(&argc, &argv);
    aui_font_autodetect(ctx);
    return aui_run(ctx, &app);
}
```

无窗口渲染：`aui_begin`、调用控件、`aui_end`，然后 `aui_render` 到任意 `aui_target`（BGRA8 或 RGBA8）；
`aui_cmds` 返回指令流本身。

## 限制

- 只支持 TrueType 轮廓（CFF 的 `.otf` 字体会被跳过），没有微调（hinting），没有字距与 OpenType 排版
  （Emoji 的 ZWJ 序列会把各个部件并排显示）；文字从左到右。彩色 Emoji 只支持 COLR 轮廓：
  位图 Emoji（`sbix`、`CBDT`，例如 Apple Color Emoji 与位图版 Noto Color Emoji）以及 COLR v1 的绘制图不会被绘制。
- Linux：只支持本机 X11 套接字（不支持 TCP 显示），没有 X 输入法（XIM），剪贴板不支持 `INCR` 分段传输；
  无边框窗口的拖动与缩放需要支持 EWMH `_NET_WM_MOVERESIZE` 的窗口管理器（常见的都支持）。
- macOS：Apple Silicon 版本由 CI 测试；二进制为临时签名（ad-hoc），未经公证。

## 许可证

MIT，见 [LICENSE](LICENSE)。`src/aui_cursor.c` 中 10 种静态指针的轮廓是
mocu-xcursor 指针主题的路径，以 CC0 1.0 Universal 贡献到公有领域。
