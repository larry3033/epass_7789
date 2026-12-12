#!/usr/bin/env python3
"""build_font_subset.py - 由 APHT.ttf 生成内嵌子集字库 APHT_mini.ttf

输入：main/assets/APHT.ttf + main/assets/charset.txt（extract_charset.py 生成）
输出：main/assets/APHT_mini.ttf（EMBED_FILES 内嵌，Tiny TTF data 模式渲染兜底）

用 fontTools.subset API（等价 pyftsubset），剔除 layout/hint 表压体积：
stb_truetype 只需要 glyf/cmap/hmtx，GSUB/GPOS/hinting 全部可丢。

依赖：pip install fonttools
"""

import os
import sys

from fontTools import subset

ROOT = os.path.normpath(os.path.join(os.path.dirname(__file__), ".."))
SRC_FONT = os.path.join(ROOT, "main", "assets", "APHT.ttf")
CHARSET = os.path.join(ROOT, "main", "assets", "charset.txt")
OUT_FONT = os.path.join(ROOT, "main", "assets", "APHT_mini.ttf")


def main():
    with open(CHARSET, encoding="utf-8") as fp:
        text = fp.read()

    opts = subset.Options()
    opts.layout_features = []          # 丢弃 GSUB/GPOS 特性（stb 不用）
    opts.hinting = False               # 丢弃 hint 指令（stb 不用）
    opts.name_IDs = [1, 2, 3, 4, 6]    # 只留基本 name 记录
    opts.notdef_outline = True
    opts.recalc_bounds = True
    # APHT.ttf 的 vmtx 表自带损坏（缺 6 字节，历史上疑似被裁剪过）；
    # stb_truetype 只做水平渲染，垂直度量表整个丢弃
    opts.drop_tables += ["DSIG", "VDMX", "LTSH", "hdmx", "vmtx", "vhea"]

    font = subset.load_font(SRC_FONT, opts)
    # 预检：报告请求字符中源字库本身就没有的（如 APHT.ttf 缺 ! ° ★ 等）。
    # 这是源字体的既有缺陷（全量内嵌时同样渲染不出），只警告不中断。
    src_cmap = font.getBestCmap()
    unavailable = sorted(c for c in set(text) if ord(c) not in src_cmap)
    if unavailable:
        print(f"WARN: {len(unavailable)} chars not in source font (will stay tofu, "
              f"same as full-font firmware): "
              + " ".join(f"U+{ord(c):04X}" for c in unavailable))
    subsetter = subset.Subsetter(options=opts)
    subsetter.populate(text=text)
    subsetter.subset(font)
    subset.save_font(font, OUT_FONT, opts)

    src_mb = os.path.getsize(SRC_FONT) / 1024
    out_kb = os.path.getsize(OUT_FONT) / 1024
    n_glyphs = font["maxp"].numGlyphs
    print(f"APHT.ttf {src_mb:.0f}KB -> APHT_mini.ttf {out_kb:.0f}KB "
          f"({n_glyphs} glyphs, {len(set(text))} chars requested)")


if __name__ == "__main__":
    sys.exit(main())
