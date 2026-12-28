#!/usr/bin/env python3
"""生成 WHATWG Encoding Standard 所需的 C 数据表。

数据来源：https://encoding.spec.whatwg.org/ 的 encodings.json 与 index-*.txt。
用法：scripts/gen_text_encoding_tables.py [--index-dir DIR] [--encodings-json FILE] [--out FILE]
"""
import argparse
import json
import re
import sys
import urllib.request
from pathlib import Path

BASE = "https://encoding.spec.whatwg.org/"
INDEX_FILES = [
    "index-big5.txt", "index-euc-kr.txt", "index-gb18030.txt",
    "index-gb18030-ranges.txt", "index-ibm866.txt",
    "index-iso-2022-jp-katakana.txt", "index-iso-8859-10.txt",
    "index-iso-8859-13.txt", "index-iso-8859-14.txt", "index-iso-8859-15.txt",
    "index-iso-8859-16.txt", "index-iso-8859-2.txt", "index-iso-8859-3.txt",
    "index-iso-8859-4.txt", "index-iso-8859-5.txt", "index-iso-8859-6.txt",
    "index-iso-8859-7.txt", "index-iso-8859-8.txt", "index-jis0208.txt",
    "index-jis0212.txt", "index-koi8-r.txt", "index-koi8-u.txt",
    "index-macintosh.txt", "index-windows-1250.txt", "index-windows-1251.txt",
    "index-windows-1252.txt", "index-windows-1253.txt", "index-windows-1254.txt",
    "index-windows-1255.txt", "index-windows-1256.txt", "index-windows-1257.txt",
    "index-windows-1258.txt", "index-windows-874.txt", "index-x-mac-cyrillic.txt",
]
SINGLE_BYTE_INDEX = {
    "IBM866": "index-ibm866.txt",
    "ISO-8859-2": "index-iso-8859-2.txt",
    "ISO-8859-3": "index-iso-8859-3.txt",
    "ISO-8859-4": "index-iso-8859-4.txt",
    "ISO-8859-5": "index-iso-8859-5.txt",
    "ISO-8859-6": "index-iso-8859-6.txt",
    "ISO-8859-7": "index-iso-8859-7.txt",
    "ISO-8859-8": "index-iso-8859-8.txt",
    "ISO-8859-8-I": "index-iso-8859-8.txt",
    "ISO-8859-10": "index-iso-8859-10.txt",
    "ISO-8859-13": "index-iso-8859-13.txt",
    "ISO-8859-14": "index-iso-8859-14.txt",
    "ISO-8859-15": "index-iso-8859-15.txt",
    "ISO-8859-16": "index-iso-8859-16.txt",
    "KOI8-R": "index-koi8-r.txt",
    "KOI8-U": "index-koi8-u.txt",
    "macintosh": "index-macintosh.txt",
    "windows-874": "index-windows-874.txt",
    "windows-1250": "index-windows-1250.txt",
    "windows-1251": "index-windows-1251.txt",
    "windows-1252": "index-windows-1252.txt",
    "windows-1253": "index-windows-1253.txt",
    "windows-1254": "index-windows-1254.txt",
    "windows-1255": "index-windows-1255.txt",
    "windows-1256": "index-windows-1256.txt",
    "windows-1257": "index-windows-1257.txt",
    "windows-1258": "index-windows-1258.txt",
    "x-mac-cyrillic": "index-x-mac-cyrillic.txt",
}

def enc_id(name):
    return "QZ_TEXT_ENC_" + re.sub(r"[^A-Za-z0-9]+", "_", name).strip("_").upper()

def fetch(url):
    with urllib.request.urlopen(url, timeout=60) as r:
        return r.read().decode("utf-8")

def load_sources(index_dir):
    idx = {}
    for f in INDEX_FILES:
        p = Path(index_dir) / f if index_dir else None
        idx[f] = p.read_text(encoding="utf-8") if p and p.exists() else fetch(BASE + f)
    labels = json.loads(fetch(BASE + "encodings.json"))
    return idx, labels

def parse_index(text, width):
    rows = {}
    for line in text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        m = re.match(r"\s*(\d+)\s+0x([0-9A-Fa-f]+)", line)
        if not m:
            continue
        rows[int(m.group(1))] = int(m.group(2), 16)
    if width == 16 and any(v > 0xFFFF for v in rows.values()):
        raise SystemExit("16 位索引中出现超出 BMP 的码点")
    return rows

def emit_array(name, rows, size, ctype="uint16_t"):
    out = [f"static const {ctype} {name}[{size}] = {{"]
    for i in range(0, size, 12):
        vals = []
        for j in range(i, min(i + 12, size)):
            v = rows.get(j, 0)
            vals.append(f"0x{v:04X}" if ctype == "uint16_t" else f"0x{v:06X}")
        out.append("    " + ", ".join(vals) + ",")
    out.append("};")
    return "\n".join(out)

def c_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--index-dir", default="",
                    help="本地 index-*.txt 缓存目录；留空则从 encoding.spec.whatwg.org 下载")
    ap.add_argument("--out", default="src/ext/qz_text_encoding_tables.h")
    ap.add_argument("--encodings-json", default="",
                    help="本地 encodings.json；留空则下载")
    args = ap.parse_args()

    idx, js_doc = load_sources(args.index_dir or None)
    if args.encodings_json and Path(args.encodings_json).exists():
        js_doc = json.loads(Path(args.encodings_json).read_text(encoding="utf-8"))

    encodings = [e for g in js_doc for e in g["encodings"]]
    ids = [enc_id(e["name"]) for e in encodings]
    if len(set(ids)) != len(ids):
        raise SystemExit("编码 ID 冲突")

    lines = [
        "/* 自动生成文件，勿手改。",
        " * 生成脚本：scripts/gen_text_encoding_tables.py",
        " * 数据来源：https://encoding.spec.whatwg.org/ (encodings.json + index-*.txt)",
        " */",
        "#ifndef QZ_TEXT_ENCODING_TABLES_H",
        "#define QZ_TEXT_ENCODING_TABLES_H",
        "",
        "typedef enum {",
    ]
    for e, eid in zip(encodings, ids):
        lines.append(f"    {eid},")
    lines += [
        "    QZ_TEXT_ENC_COUNT",
        "} qz_text_encoding_id_t;",
        "",
        "static const char *const qz_text_encoding_names[QZ_TEXT_ENC_COUNT] = {",
    ]
    for eid, e in zip(ids, encodings):
        lines.append(f"    [{eid}] = {c_str(e['name'])},")
    lines.append("};")
    lines.append("")
    lines.append("/* TextDecoder.encoding 返回编码名的 ASCII 小写形式。 */")
    lines.append("static const char *const qz_text_encoding_js_names[QZ_TEXT_ENC_COUNT] = {")
    for eid, e in zip(ids, encodings):
        lines.append(f"    [{eid}] = {c_str(e['name'].lower())},")
    lines.append("};")
    lines.append("")

    # 单字节索引表：ISO-8859-8 与 ISO-8859-8-I 共用一张索引。
    legacy_start = len(lines)
    seen_sb = {}
    for e in encodings:
        name = e["name"]
        fname = SINGLE_BYTE_INDEX.get(name)
        if not fname:
            continue
        if fname in seen_sb:
            continue
        rows = parse_index(idx[fname], 16)
        arr = "qz_sb_" + re.sub(r"[^a-z0-9]+", "_", name.lower()).strip("_")
        seen_sb[fname] = arr
        lines.append(emit_array(arr, rows, 128))
        lines.append("")

    lines.append("static const uint16_t *qz_text_single_byte_index(qz_text_encoding_id_t enc)")
    lines.append("{")
    lines.append("    switch (enc) {")
    for e in encodings:
        fname = SINGLE_BYTE_INDEX.get(e["name"])
        if fname:
            lines.append(f"    case {enc_id(e['name'])}: return {seen_sb[fname]};")
    lines.append("    default: return NULL;")
    lines.append("    }")
    lines.append("}")
    lines.append("")

    multi = {
        "index-big5.txt": "qz_idx_big5",
        "index-euc-kr.txt": "qz_idx_euc_kr",
        "index-gb18030.txt": "qz_idx_gb18030",
        "index-jis0208.txt": "qz_idx_jis0208",
        "index-jis0212.txt": "qz_idx_jis0212",
        "index-iso-2022-jp-katakana.txt": "qz_idx_iso2022jp_katakana",
    }
    for fname, arr in multi.items():
        width = 32 if fname == "index-big5.txt" else 16
        ctype = "uint32_t" if width == 32 else "uint16_t"
        rows = parse_index(idx[fname], width)
        size = max(rows) + 1
        lines.append(f"#define {arr.upper()}_SIZE {size}")
        lines.append(emit_array(arr, rows, size, ctype))
        lines.append("")

    ranges = []
    for line in idx["index-gb18030-ranges.txt"].splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        m = re.match(r"\s*(\d+)\s+0x([0-9A-Fa-f]+)", line)
        if m:
            ranges.append((int(m.group(1)), int(m.group(2), 16)))
    lines.append(f"#define QZ_IDX_GB18030_RANGES_SIZE {len(ranges)}")
    lines.append("static const uint32_t qz_idx_gb18030_ranges[QZ_IDX_GB18030_RANGES_SIZE][2] = {")
    for i in range(0, len(ranges), 4):
        chunk = ranges[i:i + 4]
        lines.append("    " + ", ".join(f"{{ {p}u, 0x{cp:04X}u }}" for p, cp in chunk) + ",")
    lines.append("};")
    lines.append("")

    lines.insert(legacy_start, "#if QZ_WITH_NONUTF_ENCODINGS")
    lines.append("#endif /* QZ_WITH_NONUTF_ENCODINGS */")
    lines.append("")

    label_entries = []
    for e in encodings:
        for lab in e["labels"]:
            label_entries.append((lab, enc_id(e["name"])))
    label_entries.sort(key=lambda x: x[0])
    lines.append("typedef struct { const char *label; qz_text_encoding_id_t enc; } qz_text_label_entry_t;")
    lines.append(f"static const qz_text_label_entry_t qz_text_label_entries[{len(label_entries)}] = {{")
    for lab, eid in label_entries:
        lines.append(f"    {{ {c_str(lab)}, {eid} }},")
    lines.append("};")
    lines.append("#define QZ_TEXT_LABEL_ENTRY_COUNT " + str(len(label_entries)))
    lines.append("")
    lines.append("#endif /* QZ_TEXT_ENCODING_TABLES_H */")
    lines.append("")

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(lines), encoding="utf-8")
    print(f"已生成 {out}：{len(encodings)} 个编码，{len(label_entries)} 个标签，"
          f"{sum(max(parse_index(idx[f], 32 if f == 'index-big5.txt' else 16).keys()) + 1 for f in multi)} 个多字节表项")

if __name__ == "__main__":
    main()
