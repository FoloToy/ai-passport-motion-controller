# 体感手柄小屏

`main/pad_art.inc` 和 `main/pad_font.inc` 已包含在源码中。直接构建固件无需额外安装工具或获取字体。下列命令均在项目根目录执行。

## 验证与预览

需要 Python 3.9 或更高版本和提供 `cc` 的 C11 编译器。预览和固件使用同一套 C 渲染代码。脚本会检查字模、横竖屏、长按、按键和传感器状态，逐像素比较 16 行增量刷新与整帧渲染，并将屏幕原始像素保存为 PNG。

```sh
python3 tools/check_pad_ui.py --preview preview
```

`preview/cn` 和 `preview/intl` 下的 `waiting.png`、`linked.png`、`install-hold.png` 分别是等待连接、网页已连接和长按进入无线安装的画面。需要运行内存和未定义行为检测时，加 `--sanitize`，编译器须支持 ASan 和 UBSan。预览不访问硬件。

## 更新 P-20 示意图

在 `tools/pad_art.cjs` 内修改 SVG。图形由脚本直接绘制，包含竖屏、挂绳孔、右侧三键、下方扬声器以及两种连接状态。使用 Node.js 20.3 或更高版本和 sharp 0.34.5 将其光栅化为两幅 214 × 112 的 RGB565 数据，写入 `main/pad_art.inc`。

```sh
npm install --prefix tools --no-save --no-package-lock sharp@0.34.5
node tools/pad_art.cjs
```

无需打包 `tools/node_modules`。重新运行预览后检查两种状态的图案与文字间距。

## 更新字库

界面文案位于 `main/pad_ui.c`，游戏翻译位于 `main/passport_pad_zh.c`。生成器从这两个文件收集字符，为常用中文另备 16 像素的 GB2312 字模。每个非空白字符均须通过非空和 `.notdef` 比对才能写入 2 位抗锯齿字库。

在装有 Xcode 命令行工具的 macOS 上，准备 Adobe 思源黑体简体中文 Medium v2.005 静态 OTF（`SourceHanSansSC-Medium.otf`，SHA-256 为 `748f858982da324885fb04188f01f77ca12f30565f645acb49121ff2528a6e69`）。将下方参数替换为该字体文件的实际路径。

```sh
python3 tools/make_pad_fonts.py SourceHanSansSC-Medium.otf
python3 tools/check_pad_ui.py --sanitize --preview preview
```

脚本通过 CoreText、CoreGraphics 和 `tools/bitmap_font.c` 生成 `main/pad_font.inc`。不同系统的栅格化结果可能有细微差异。衍生字库 Passport Pad Sans 遵守 SIL OFL 1.1，随包保留 `NOTICES/SourceHanSansSC-v2.005-OFL.txt`。
