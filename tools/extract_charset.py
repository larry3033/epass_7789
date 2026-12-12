#!/usr/bin/env python3
"""extract_charset.py - 从源码字符串字面量提取字符集

扫描 main/ 下全部 .c/.h，提取字符串字面量中的唯一字符（剔除注释），
并集上可打印 ASCII 与常用符号，输出 main/assets/charset.txt。
charset.txt 是 build_font_subset.py 的输入（pyftsubset 子集化 APHT.ttf）。

⚠️ 改了 UI 文案（新增中文字符串）后必须重跑本脚本 + build_font_subset.py，
否则兜底子集字库缺字显示豆腐块。构建系统不自动跟踪源码→字库依赖。
"""

import os
import re
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(__file__), ".."))
SCAN_DIR = os.path.join(ROOT, "main")
OUT_PATH = os.path.join(ROOT, "main", "assets", "charset.txt")

# 手工兜底符号：历史上 APHT.ttf 选中即因其含 √●→（见 README），
# 加上 UI 常用装饰/方向符号，防止源码漏用导致缺字
EXTRA_SYMBOLS = "√●→←↑↓■□◆★☆○◇·—…∶°"
# 中文常用标点（引号/书名号等全角符号）
EXTRA_PUNCT = "，。！？；：、（）《》“”‘’【】—…％"


def extract_strings(text):
    """简易 C 词法：跳过注释，逐字符扫出 "..." 字符串内容（处理转义）。"""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":        # 行注释
            while i < n and text[i] != "\n":
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":      # 块注释
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif c == '"':                                            # 字符串
            i += 1
            buf = []
            while i < n and text[i] != '"':
                if text[i] == "\\" and i + 1 < n:                # 转义（含 UTF-8 原样字节）
                    buf.append(text[i])
                    i += 1
                    buf.append(text[i])
                else:
                    buf.append(text[i])
                i += 1
            out.append("".join(buf))
        elif c == "'":                                            # 字符常量（跳过）
            i += 1
            while i < n and text[i] != "'":
                if text[i] == "\\":
                    i += 1
                i += 1
        i += 1
    return out


def main():
    chars = set(chr(c) for c in range(0x20, 0x7F))   # 可打印 ASCII 全量
    chars |= set(EXTRA_SYMBOLS) | set(EXTRA_PUNCT)

    n_files, n_strs = 0, 0
    for dirpath, _dirs, files in os.walk(SCAN_DIR):
        for f in files:
            if not f.endswith((".c", ".h")):
                continue
            path = os.path.join(dirpath, f)
            with open(path, encoding="utf-8", errors="ignore") as fp:
                text = fp.read()
            strings = extract_strings(text)
            n_files += 1
            n_strs += len(strings)
            for s in strings:
                chars |= set(s)

    chars.discard("\n")
    chars.discard("\r")
    chars.discard("\t")
    charset = "".join(sorted(chars))
    with open(OUT_PATH, "w", encoding="utf-8", newline="\n") as fp:
        fp.write(charset)
    print(f"scanned {n_files} files, {n_strs} strings -> "
          f"{len(charset)} unique chars -> {OUT_PATH}")


if __name__ == "__main__":
    sys.exit(main())
