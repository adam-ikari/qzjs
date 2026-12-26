/*
 * Native TextEncoder / TextDecoder implementation.
 *
 * 默认完整支持 WHATWG Encoding Standard 的全部编码（UTF-8、UTF-16LE/BE、
 * 全部 legacy 单字节与多字节编码、x-user-defined）。设置
 * QZ_WITH_NONUTF_ENCODINGS=0 时只保留 UTF-8/UTF-16，便于裁剪体积。
 *
 * 这是 Encoding Standard 全局对象的唯一实现，没有 JS polyfill 层。
 */

#include "base/qz_rt.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifndef QZ_WITH_NONUTF_ENCODINGS
#define QZ_WITH_NONUTF_ENCODINGS 1
#endif
#include "qz_text_encoding_tables.h"

#define QZ_TEXTBUF_INIT 64

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} qz_textbuf_t;

static int qz_textbuf_reserve(JSContext *ctx, qz_textbuf_t *b, size_t extra)
{
    if (extra > (size_t)-1 - b->len) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    size_t need = b->len + extra;
    if (need <= b->cap)
        return 0;
    size_t cap = b->cap ? b->cap : QZ_TEXTBUF_INIT;
    while (cap < need) {
        if (cap > (size_t)-1 / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    uint8_t *p = (uint8_t *)js_realloc(ctx, b->data, cap);
    if (!p)
        return -1;
    b->data = p;
    b->cap = cap;
    return 0;
}

static int qz_textbuf_append_cp(JSContext *ctx, qz_textbuf_t *b, uint32_t cp)
{
    uint8_t tmp[4];
    size_t n;
    if (cp < 0x80) {
        tmp[0] = (uint8_t)cp;
        n = 1;
    } else if (cp < 0x800) {
        tmp[0] = (uint8_t)(0xC0 | (cp >> 6));
        tmp[1] = (uint8_t)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (uint8_t)(0xE0 | (cp >> 12));
        tmp[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (uint8_t)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        tmp[0] = (uint8_t)(0xF0 | (cp >> 18));
        tmp[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (uint8_t)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if (qz_textbuf_reserve(ctx, b, n) < 0)
        return -1;
    memcpy(b->data + b->len, tmp, n);
    b->len += n;
    return 0;
}

typedef struct {
    qz_text_encoding_id_t encoding;
    bool fatal;
    bool ignore_bom;
    bool do_not_flush;
    bool bom_seen;

    /* UTF-8 解码状态。 */
    bool u8_mid;
    uint8_t u8_needed;
    uint8_t u8_seen;
    uint8_t u8_lower;
    uint8_t u8_upper;
    uint32_t u8_cp;

    /* UTF-16 解码状态。 */
    bool u16_have_byte;
    uint8_t u16_byte;
    bool u16_have_high;
    uint16_t u16_high;

    /* gb18030 / GBK 解码状态。 */
    uint8_t gb_first;
    uint8_t gb_second;
    uint8_t gb_third;

    /* Big5 / EUC-JP / Shift_JIS / EUC-KR 共用的 lead 字节状态。 */
    uint8_t lead;
    bool euc_jp_jis0212;

    /* ISO-2022-JP 解码状态。 */
    uint8_t iso_state;
    uint8_t iso_output_state;
    uint8_t iso_leading;
    bool iso_output;
} qz_textdecoder_state_t;

enum {
    QZ_ISO_STATE_ASCII = 0,
    QZ_ISO_STATE_ROMAN,
    QZ_ISO_STATE_KATAKANA,
    QZ_ISO_STATE_LEAD,
    QZ_ISO_STATE_TRAIL,
    QZ_ISO_STATE_ESC_START,
    QZ_ISO_STATE_ESC
};

static void qz_textdecoder_reset_codec(qz_textdecoder_state_t *st)
{
    st->bom_seen = false;
    st->u8_mid = false;
    st->u8_needed = 0;
    st->u8_seen = 0;
    st->u8_lower = 0x80;
    st->u8_upper = 0xBF;
    st->u8_cp = 0;
    st->u16_have_byte = false;
    st->u16_byte = 0;
    st->u16_have_high = false;
    st->u16_high = 0;
    st->gb_first = 0;
    st->gb_second = 0;
    st->gb_third = 0;
    st->lead = 0;
    st->euc_jp_jis0212 = false;
    st->iso_state = QZ_ISO_STATE_ASCII;
    st->iso_output_state = QZ_ISO_STATE_ASCII;
    st->iso_leading = 0;
    st->iso_output = false;
}

static int qz_textdec_emit(JSContext *ctx, qz_textdecoder_state_t *st,
                           qz_textbuf_t *out, uint32_t cp)
{
    if (!st->bom_seen &&
        (st->encoding == QZ_TEXT_ENC_UTF_8 ||
         st->encoding == QZ_TEXT_ENC_UTF_16BE ||
         st->encoding == QZ_TEXT_ENC_UTF_16LE)) {
        st->bom_seen = true;
        if (cp == 0xFEFF && !st->ignore_bom)
            return 0;
    }
    return qz_textbuf_append_cp(ctx, out, cp);
}

static int qz_textdec_error(JSContext *ctx, qz_textdecoder_state_t *st,
                            qz_textbuf_t *out, const char *msg)
{
    if (st->fatal) {
        JS_ThrowTypeError(ctx, "%s", msg);
        return -1;
    }
    return qz_textdec_emit(ctx, st, out, 0xFFFD);
}

static int qz_textdec_utf8_byte(JSContext *ctx, qz_textdecoder_state_t *st,
                                qz_textbuf_t *out, uint8_t b)
{
    for (;;) {
        if (!st->u8_mid) {
            if (b < 0x80)
                return qz_textdec_emit(ctx, st, out, b);
            if (b >= 0xC2 && b <= 0xDF) {
                st->u8_mid = true;
                st->u8_needed = 1;
                st->u8_seen = 0;
                st->u8_cp = b & 0x1F;
                st->u8_lower = 0x80;
                st->u8_upper = 0xBF;
                return 0;
            }
            if (b >= 0xE0 && b <= 0xEF) {
                st->u8_mid = true;
                st->u8_needed = 2;
                st->u8_seen = 0;
                st->u8_cp = b & 0x0F;
                st->u8_lower = (b == 0xE0) ? 0xA0 : 0x80;
                st->u8_upper = (b == 0xED) ? 0x9F : 0xBF;
                return 0;
            }
            if (b >= 0xF0 && b <= 0xF4) {
                st->u8_mid = true;
                st->u8_needed = 3;
                st->u8_seen = 0;
                st->u8_cp = b & 0x07;
                st->u8_lower = (b == 0xF0) ? 0x90 : 0x80;
                st->u8_upper = (b == 0xF4) ? 0x8F : 0xBF;
                return 0;
            }
            return qz_textdec_error(ctx, st, out, "invalid UTF-8 sequence");
        }

        if (b < st->u8_lower || b > st->u8_upper) {
            st->u8_mid = false;
            st->u8_needed = 0;
            st->u8_seen = 0;
            st->u8_lower = 0x80;
            st->u8_upper = 0xBF;
            st->u8_cp = 0;
            if (qz_textdec_error(ctx, st, out, "invalid UTF-8 sequence") < 0)
                return -1;
            continue;   /* reprocess this byte in the start state */
        }

        st->u8_cp = (st->u8_cp << 6) | (b & 0x3F);
        st->u8_seen++;
        st->u8_lower = 0x80;
        st->u8_upper = 0xBF;
        if (st->u8_seen != st->u8_needed)
            return 0;

        uint32_t cp = st->u8_cp;
        st->u8_mid = false;
        st->u8_needed = 0;
        st->u8_seen = 0;
        st->u8_cp = 0;
        return qz_textdec_emit(ctx, st, out, cp);
    }
}

static int qz_textdec_utf16_unit(JSContext *ctx, qz_textdecoder_state_t *st,
                                 qz_textbuf_t *out, uint16_t u)
{
    for (;;) {
        if (st->u16_have_high) {
            if (u >= 0xDC00 && u <= 0xDFFF) {
                uint32_t cp = 0x10000u +
                              ((uint32_t)(st->u16_high - 0xD800) << 10) +
                              (uint32_t)(u - 0xDC00);
                st->u16_have_high = false;
                st->u16_high = 0;
                return qz_textdec_emit(ctx, st, out, cp);
            }
            st->u16_have_high = false;
            st->u16_high = 0;
            if (qz_textdec_error(ctx, st, out,
                                 "unpaired UTF-16 high surrogate") < 0)
                return -1;
        }
        if (u >= 0xD800 && u <= 0xDBFF) {
            st->u16_have_high = true;
            st->u16_high = u;
            return 0;
        }
        if (u >= 0xDC00 && u <= 0xDFFF)
            return qz_textdec_error(ctx, st, out,
                                    "unpaired UTF-16 low surrogate");
        return qz_textdec_emit(ctx, st, out, u);
    }
}

static int qz_label_cmp(const char *s, size_t len, const char *lit)
{
    size_t i = 0;
    for (; i < len && lit[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z')
            c = (unsigned char)(c - 'A' + 'a');
        unsigned char d = (unsigned char)lit[i];
        if (c != d)
            return c < d ? -1 : 1;
    }
    if (i == len && lit[i] == '\0')
        return 0;
    return i == len ? -1 : 1;
}

static bool qz_is_ascii_ws(unsigned char c)
{
    return c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ';
}

static bool qz_text_resolve_label(const char *label, size_t len,
                                  qz_text_encoding_id_t *out)
{
    while (len > 0 && qz_is_ascii_ws((unsigned char)label[0])) {
        label++;
        len--;
    }
    while (len > 0 && qz_is_ascii_ws((unsigned char)label[len - 1]))
        len--;

    size_t lo = 0, hi = QZ_TEXT_LABEL_ENTRY_COUNT;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = qz_label_cmp(label, len, qz_text_label_entries[mid].label);
        if (c == 0) {
            qz_text_encoding_id_t enc = qz_text_label_entries[mid].enc;
            /* TextDecoder 构造对 replacement 标签也必须抛 RangeError。 */
            if (enc == QZ_TEXT_ENC_REPLACEMENT)
                return false;
#if !QZ_WITH_NONUTF_ENCODINGS
            if (enc != QZ_TEXT_ENC_UTF_8 &&
                enc != QZ_TEXT_ENC_UTF_16LE &&
                enc != QZ_TEXT_ENC_UTF_16BE)
                return false;
#endif
            *out = enc;
            return true;
        }
        if (c < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    return false;
}

static const char *qz_text_encoding_name(qz_text_encoding_id_t enc)
{
    if (enc < QZ_TEXT_ENC_COUNT)
        return qz_text_encoding_js_names[enc];
    return "utf-8";
}

#if QZ_WITH_NONUTF_ENCODINGS
/* 输入队列：支持按规范把 1..3 个字节放回队列头部重新处理。 */
typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    uint8_t push[16];
    size_t sp;
} qz_in_t;

static bool qz_in_next(qz_in_t *in, uint8_t *out)
{
    if (in->sp > 0) {
        *out = in->push[--in->sp];
        return true;
    }
    if (in->pos < in->len) {
        *out = in->data[in->pos++];
        return true;
    }
    return false;
}

static void qz_in_restore1(qz_in_t *in, uint8_t a)
{
    if (in->sp < sizeof(in->push))
        in->push[in->sp++] = a;
}

static void qz_in_restore2(qz_in_t *in, uint8_t a, uint8_t b)
{
    qz_in_restore1(in, b);
    qz_in_restore1(in, a);
}

static void qz_in_restore3(qz_in_t *in, uint8_t a, uint8_t b, uint8_t c)
{
    qz_in_restore1(in, c);
    qz_in_restore1(in, b);
    qz_in_restore1(in, a);
}

static uint32_t qz_idx16_lookup(const uint16_t *idx, size_t size, uint32_t p)
{
    return p < size ? idx[p] : 0;
}

static uint32_t qz_idx32_lookup(const uint32_t *idx, size_t size, uint32_t p)
{
    return p < size ? idx[p] : 0;
}

static bool qz_gb18030_range_cp(uint32_t pointer, uint32_t *out)
{
    if ((pointer > 39419u && pointer < 189000u) || pointer > 1237575u)
        return false;
    if (pointer == 7457u) {
        *out = 0xE7C7u;
        return true;
    }
    size_t lo = 0, hi = QZ_IDX_GB18030_RANGES_SIZE;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (qz_idx_gb18030_ranges[mid][0] <= pointer)
            lo = mid;
        else
            hi = mid;
    }
    *out = qz_idx_gb18030_ranges[lo][1] +
           (pointer - qz_idx_gb18030_ranges[lo][0]);
    return true;
}

static int qz_textdec_emit2(JSContext *ctx, qz_textdecoder_state_t *st,
                            qz_textbuf_t *out, uint32_t a, uint32_t b)
{
    if (qz_textdec_emit(ctx, st, out, a) < 0)
        return -1;
    return qz_textdec_emit(ctx, st, out, b);
}

static int qz_textdec_single_byte(JSContext *ctx, qz_textdecoder_state_t *st,
                                  qz_textbuf_t *out,
                                  const uint8_t *data, size_t len)
{
    const uint16_t *idx = qz_text_single_byte_index(st->encoding);
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        uint32_t cp;
        if (b < 0x80) {
            cp = b;
        } else {
            uint16_t v = idx ? idx[b - 0x80] : 0;
            if (!v) {
                if (qz_textdec_error(ctx, st, out,
                                     "invalid single-byte sequence") < 0)
                    return -1;
                continue;
            }
            cp = v;
        }
        if (qz_textdec_emit(ctx, st, out, cp) < 0)
            return -1;
    }
    return 0;
}

static int qz_textdec_x_user_defined(JSContext *ctx,
                                     qz_textdecoder_state_t *st,
                                     qz_textbuf_t *out,
                                     const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        uint32_t cp = b < 0x80 ? (uint32_t)b : 0xF780u + b - 0x80u;
        if (qz_textdec_emit(ctx, st, out, cp) < 0)
            return -1;
    }
    return 0;
}

static int qz_textdec_gb18030(JSContext *ctx, qz_textdecoder_state_t *st,
                              qz_textbuf_t *out,
                              const uint8_t *data, size_t len, bool flush)
{
    qz_in_t in = { data, len, 0, {0}, 0 };
    for (;;) {
        uint8_t b;
        if (!qz_in_next(&in, &b)) {
            if (!flush)
                return 0;
            if (st->gb_first || st->gb_second || st->gb_third) {
                st->gb_first = st->gb_second = st->gb_third = 0;
                if (qz_textdec_error(ctx, st, out,
                                     "incomplete gb18030 sequence") < 0)
                    return -1;
            }
            return 0;
        }
        if (st->gb_third) {
            if (b < 0x30 || b > 0x39) {
                uint8_t second = st->gb_second, third = st->gb_third;
                st->gb_first = st->gb_second = st->gb_third = 0;
                qz_in_restore3(&in, second, third, b);
                if (qz_textdec_error(ctx, st, out,
                                     "invalid gb18030 four-byte sequence") < 0)
                    return -1;
                continue;
            }
            uint32_t pointer =
                (uint32_t)(st->gb_first - 0x81) * (10u * 126u * 10u) +
                (uint32_t)(st->gb_second - 0x30) * (10u * 126u) +
                (uint32_t)(st->gb_third - 0x81) * 10u +
                (uint32_t)(b - 0x30);
            st->gb_first = st->gb_second = st->gb_third = 0;
            uint32_t cp;
            if (!qz_gb18030_range_cp(pointer, &cp)) {
                if (qz_textdec_error(ctx, st, out,
                                     "invalid gb18030 code point") < 0)
                    return -1;
                continue;
            }
            if (qz_textdec_emit(ctx, st, out, cp) < 0)
                return -1;
            continue;
        }
        if (st->gb_second) {
            if (b >= 0x81 && b <= 0xFE) {
                st->gb_third = b;
                continue;
            }
            uint8_t second = st->gb_second;
            st->gb_first = st->gb_second = 0;
            qz_in_restore2(&in, second, b);
            if (qz_textdec_error(ctx, st, out,
                                 "invalid gb18030 four-byte sequence") < 0)
                return -1;
            continue;
        }
        if (st->gb_first) {
            if (b >= 0x30 && b <= 0x39) {
                st->gb_second = b;
                continue;
            }
            uint8_t leading = st->gb_first;
            st->gb_first = 0;
            uint32_t pointer = UINT32_MAX;
            uint32_t offset = b < 0x7F ? 0x40u : 0x41u;
            if ((b >= 0x40 && b <= 0x7E) || (b >= 0x80 && b <= 0xFE))
                pointer = (uint32_t)(leading - 0x81) * 190u +
                          (uint32_t)(b - offset);
            uint32_t cp = pointer != UINT32_MAX
                              ? qz_idx16_lookup(qz_idx_gb18030,
                                                QZ_IDX_GB18030_SIZE, pointer)
                              : 0;
            if (cp) {
                if (qz_textdec_emit(ctx, st, out, cp) < 0)
                    return -1;
            } else {
                if (b < 0x80)
                    qz_in_restore1(&in, b);
                if (qz_textdec_error(ctx, st, out,
                                     "invalid gb18030 two-byte sequence") < 0)
                    return -1;
            }
            continue;
        }
        if (b < 0x80) {
            if (qz_textdec_emit(ctx, st, out, b) < 0)
                return -1;
        } else if (b == 0x80) {
            if (qz_textdec_emit(ctx, st, out, 0x20ACu) < 0)
                return -1;
        } else if (b >= 0x81 && b <= 0xFE) {
            st->gb_first = b;
        } else {
            if (qz_textdec_error(ctx, st, out, "invalid gb18030 byte") < 0)
                return -1;
        }
    }
}

static int qz_textdec_big5(JSContext *ctx, qz_textdecoder_state_t *st,
                           qz_textbuf_t *out,
                           const uint8_t *data, size_t len, bool flush)
{
    qz_in_t in = { data, len, 0, {0}, 0 };
    for (;;) {
        uint8_t b;
        if (!qz_in_next(&in, &b)) {
            if (!flush)
                return 0;
            if (st->lead) {
                st->lead = 0;
                if (qz_textdec_error(ctx, st, out,
                                     "incomplete Big5 sequence") < 0)
                    return -1;
            }
            return 0;
        }
        if (st->lead) {
            uint8_t leading = st->lead;
            st->lead = 0;
            uint32_t pointer = UINT32_MAX;
            uint32_t offset = b < 0x7F ? 0x40u : 0x62u;
            if ((b >= 0x40 && b <= 0x7E) || (b >= 0xA1 && b <= 0xFE))
                pointer = (uint32_t)(leading - 0x81) * 157u +
                          (uint32_t)(b - offset);
            uint32_t a = 0, c = 0;
            if (pointer == 1133) { a = 0x00CA; c = 0x0304; }
            else if (pointer == 1135) { a = 0x00CA; c = 0x030C; }
            else if (pointer == 1164) { a = 0x00EA; c = 0x0304; }
            else if (pointer == 1166) { a = 0x00EA; c = 0x030C; }
            if (a) {
                if (qz_textdec_emit2(ctx, st, out, a, c) < 0)
                    return -1;
                continue;
            }
            uint32_t cp = pointer != UINT32_MAX
                              ? qz_idx32_lookup(qz_idx_big5,
                                                QZ_IDX_BIG5_SIZE, pointer)
                              : 0;
            if (cp) {
                if (qz_textdec_emit(ctx, st, out, cp) < 0)
                    return -1;
            } else {
                if (b < 0x80)
                    qz_in_restore1(&in, b);
                if (qz_textdec_error(ctx, st, out,
                                     "invalid Big5 sequence") < 0)
                    return -1;
            }
            continue;
        }
        if (b < 0x80) {
            if (qz_textdec_emit(ctx, st, out, b) < 0)
                return -1;
        } else if (b >= 0x81 && b <= 0xFE) {
            st->lead = b;
        } else {
            if (qz_textdec_error(ctx, st, out, "invalid Big5 byte") < 0)
                return -1;
        }
    }
}

static int qz_textdec_euc_jp(JSContext *ctx, qz_textdecoder_state_t *st,
                             qz_textbuf_t *out,
                             const uint8_t *data, size_t len, bool flush)
{
    qz_in_t in = { data, len, 0, {0}, 0 };
    for (;;) {
        uint8_t b;
        if (!qz_in_next(&in, &b)) {
            if (!flush)
                return 0;
            if (st->lead) {
                st->lead = 0;
                if (qz_textdec_error(ctx, st, out,
                                     "incomplete EUC-JP sequence") < 0)
                    return -1;
            }
            return 0;
        }
        if (st->lead == 0x8E && b >= 0xA1 && b <= 0xDF) {
            st->lead = 0;
            if (qz_textdec_emit(ctx, st, out, 0xFF61u - 0xA1u + b) < 0)
                return -1;
            continue;
        }
        if (st->lead == 0x8F && b >= 0xA1 && b <= 0xFE) {
            st->euc_jp_jis0212 = true;
            st->lead = b;
            continue;
        }
        if (st->lead) {
            uint8_t leading = st->lead;
            st->lead = 0;
            uint32_t cp = 0;
            if (leading >= 0xA1 && leading <= 0xFE &&
                b >= 0xA1 && b <= 0xFE) {
                uint32_t pointer =
                    (uint32_t)(leading - 0xA1) * 94u + (b - 0xA1);
                if (st->euc_jp_jis0212)
                    cp = qz_idx16_lookup(qz_idx_jis0212,
                                         QZ_IDX_JIS0212_SIZE, pointer);
                else
                    cp = qz_idx16_lookup(qz_idx_jis0208,
                                         QZ_IDX_JIS0208_SIZE, pointer);
            }
            st->euc_jp_jis0212 = false;
            if (cp) {
                if (qz_textdec_emit(ctx, st, out, cp) < 0)
                    return -1;
            } else {
                if (b < 0x80)
                    qz_in_restore1(&in, b);
                if (qz_textdec_error(ctx, st, out,
                                     "invalid EUC-JP sequence") < 0)
                    return -1;
            }
            continue;
        }
        if (b < 0x80) {
            if (qz_textdec_emit(ctx, st, out, b) < 0)
                return -1;
        } else if (b == 0x8E || b == 0x8F || (b >= 0xA1 && b <= 0xFE)) {
            st->lead = b;
        } else {
            if (qz_textdec_error(ctx, st, out, "invalid EUC-JP byte") < 0)
                return -1;
        }
    }
}

static int qz_textdec_iso2022jp(JSContext *ctx, qz_textdecoder_state_t *st,
                               qz_textbuf_t *out,
                               const uint8_t *data, size_t len, bool flush)
{
    qz_in_t in = { data, len, 0, {0}, 0 };
    for (;;) {
        uint8_t b;
        if (!qz_in_next(&in, &b)) {
            if (!flush)
                return 0;
            switch (st->iso_state) {
            case QZ_ISO_STATE_TRAIL:
                st->iso_state = QZ_ISO_STATE_LEAD;
                if (qz_textdec_error(ctx, st, out,
                                     "incomplete ISO-2022-JP sequence") < 0)
                    return -1;
                return 0;
            case QZ_ISO_STATE_ESC_START:
                st->iso_output = false;
                st->iso_state = st->iso_output_state;
                if (qz_textdec_error(ctx, st, out,
                                     "incomplete ISO-2022-JP escape") < 0)
                    return -1;
                return 0;
            case QZ_ISO_STATE_ESC:
                if (st->iso_leading)
                    qz_in_restore1(&in, st->iso_leading);
                st->iso_leading = 0;
                st->iso_output = false;
                st->iso_state = st->iso_output_state;
                if (qz_textdec_error(ctx, st, out,
                                     "incomplete ISO-2022-JP escape") < 0)
                    return -1;
                continue;
            default:
                return 0;
            }
        }

        switch (st->iso_state) {
        case QZ_ISO_STATE_ASCII:
            if (b == 0x1B) {
                st->iso_state = QZ_ISO_STATE_ESC_START;
            } else if (b <= 0x7F && b != 0x0E && b != 0x0F) {
                st->iso_output = false;
                if (qz_textdec_emit(ctx, st, out, b) < 0)
                    return -1;
            } else {
                st->iso_output = false;
                if (qz_textdec_error(ctx, st, out,
                                     "invalid ISO-2022-JP byte") < 0)
                    return -1;
            }
            break;
        case QZ_ISO_STATE_ROMAN:
            if (b == 0x1B) {
                st->iso_state = QZ_ISO_STATE_ESC_START;
            } else if (b == 0x5C) {
                st->iso_output = false;
                if (qz_textdec_emit(ctx, st, out, 0x00A5u) < 0)
                    return -1;
            } else if (b == 0x7E) {
                st->iso_output = false;
                if (qz_textdec_emit(ctx, st, out, 0x203Eu) < 0)
                    return -1;
            } else if (b <= 0x7F && b != 0x0E && b != 0x0F) {
                st->iso_output = false;
                if (qz_textdec_emit(ctx, st, out, b) < 0)
                    return -1;
            } else {
                st->iso_output = false;
                if (qz_textdec_error(ctx, st, out,
                                     "invalid ISO-2022-JP byte") < 0)
                    return -1;
            }
            break;
        case QZ_ISO_STATE_KATAKANA:
            if (b == 0x1B) {
                st->iso_state = QZ_ISO_STATE_ESC_START;
            } else if (b >= 0x21 && b <= 0x5F) {
                st->iso_output = false;
                if (qz_textdec_emit(ctx, st, out, 0xFF61u - 0x21u + b) < 0)
                    return -1;
            } else {
                st->iso_output = false;
                if (qz_textdec_error(ctx, st, out,
                                     "invalid ISO-2022-JP byte") < 0)
                    return -1;
            }
            break;
        case QZ_ISO_STATE_LEAD:
            if (b == 0x1B) {
                st->iso_state = QZ_ISO_STATE_ESC_START;
            } else if (b >= 0x21 && b <= 0x7E) {
                st->iso_output = false;
                st->iso_leading = b;
                st->iso_state = QZ_ISO_STATE_TRAIL;
            } else {
                st->iso_output = false;
                if (qz_textdec_error(ctx, st, out,
                                     "invalid ISO-2022-JP byte") < 0)
                    return -1;
            }
            break;
        case QZ_ISO_STATE_TRAIL:
            if (b == 0x1B) {
                st->iso_state = QZ_ISO_STATE_ESC_START;
                if (qz_textdec_error(ctx, st, out,
                                     "invalid ISO-2022-JP sequence") < 0)
                    return -1;
            } else if (b >= 0x21 && b <= 0x7E) {
                st->iso_state = QZ_ISO_STATE_LEAD;
                uint32_t pointer =
                    (uint32_t)(st->iso_leading - 0x21) * 94u +
                    (uint32_t)(b - 0x21);
                uint32_t cp = qz_idx16_lookup(qz_idx_jis0208,
                                              QZ_IDX_JIS0208_SIZE, pointer);
                if (!cp) {
                    if (qz_textdec_error(ctx, st, out,
                                         "invalid ISO-2022-JP sequence") < 0)
                        return -1;
                } else if (qz_textdec_emit(ctx, st, out, cp) < 0) {
                    return -1;
                }
            } else {
                st->iso_state = QZ_ISO_STATE_LEAD;
                if (qz_textdec_error(ctx, st, out,
                                     "invalid ISO-2022-JP sequence") < 0)
                    return -1;
            }
            break;
        case QZ_ISO_STATE_ESC_START:
            if (b == 0x24 || b == 0x28) {
                st->iso_leading = b;
                st->iso_state = QZ_ISO_STATE_ESC;
            } else {
                qz_in_restore1(&in, b);
                st->iso_output = false;
                st->iso_state = st->iso_output_state;
                if (qz_textdec_error(ctx, st, out,
                                     "invalid ISO-2022-JP escape") < 0)
                    return -1;
            }
            break;
        case QZ_ISO_STATE_ESC: {
            uint8_t leading = st->iso_leading;
            st->iso_leading = 0;
            uint8_t state = 0xFF;
            if (leading == 0x28 && b == 0x42)
                state = QZ_ISO_STATE_ASCII;
            else if (leading == 0x28 && b == 0x4A)
                state = QZ_ISO_STATE_ROMAN;
            else if (leading == 0x28 && b == 0x49)
                state = QZ_ISO_STATE_KATAKANA;
            else if (leading == 0x24 && (b == 0x40 || b == 0x42))
                state = QZ_ISO_STATE_LEAD;
            if (state != 0xFF) {
                st->iso_state = state;
                st->iso_output_state = state;
                bool output = st->iso_output;
                st->iso_output = true;
                if (output) {
                    if (qz_textdec_error(ctx, st, out,
                                         "invalid ISO-2022-JP escape") < 0)
                        return -1;
                }
            } else {
                qz_in_restore2(&in, leading, b);
                st->iso_output = false;
                st->iso_state = st->iso_output_state;
                if (qz_textdec_error(ctx, st, out,
                                     "invalid ISO-2022-JP escape") < 0)
                    return -1;
            }
            break;
        }
        default:
            return 0;
        }
    }
}

static int qz_textdec_shift_jis(JSContext *ctx, qz_textdecoder_state_t *st,
                                qz_textbuf_t *out,
                                const uint8_t *data, size_t len, bool flush)
{
    qz_in_t in = { data, len, 0, {0}, 0 };
    for (;;) {
        uint8_t b;
        if (!qz_in_next(&in, &b)) {
            if (!flush)
                return 0;
            if (st->lead) {
                st->lead = 0;
                if (qz_textdec_error(ctx, st, out,
                                     "incomplete Shift_JIS sequence") < 0)
                    return -1;
            }
            return 0;
        }
        if (st->lead) {
            uint8_t leading = st->lead;
            st->lead = 0;
            uint32_t pointer = UINT32_MAX;
            uint32_t offset = b < 0x7F ? 0x40u : 0x41u;
            uint32_t leading_offset = leading < 0xA0 ? 0x81u : 0xC1u;
            if ((b >= 0x40 && b <= 0x7E) || (b >= 0x80 && b <= 0xFC))
                pointer = (uint32_t)(leading - leading_offset) * 188u +
                          (uint32_t)(b - offset);
            if (pointer != UINT32_MAX &&
                pointer >= 8836 && pointer <= 10715) {
                if (qz_textdec_emit(ctx, st, out,
                                    0xE000u - 8836u + pointer) < 0)
                    return -1;
                continue;
            }
            uint32_t cp = pointer != UINT32_MAX
                              ? qz_idx16_lookup(qz_idx_jis0208,
                                                QZ_IDX_JIS0208_SIZE, pointer)
                              : 0;
            if (cp) {
                if (qz_textdec_emit(ctx, st, out, cp) < 0)
                    return -1;
            } else {
                if (b < 0x80)
                    qz_in_restore1(&in, b);
                if (qz_textdec_error(ctx, st, out,
                                     "invalid Shift_JIS sequence") < 0)
                    return -1;
            }
            continue;
        }
        if (b < 0x80 || b == 0x80) {
            if (qz_textdec_emit(ctx, st, out, b) < 0)
                return -1;
        } else if (b >= 0xA1 && b <= 0xDF) {
            if (qz_textdec_emit(ctx, st, out, 0xFF61u - 0xA1u + b) < 0)
                return -1;
        } else if ((b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC)) {
            st->lead = b;
        } else {
            if (qz_textdec_error(ctx, st, out,
                                 "invalid Shift_JIS byte") < 0)
                return -1;
        }
    }
}

static int qz_textdec_euc_kr(JSContext *ctx, qz_textdecoder_state_t *st,
                             qz_textbuf_t *out,
                             const uint8_t *data, size_t len, bool flush)
{
    qz_in_t in = { data, len, 0, {0}, 0 };
    for (;;) {
        uint8_t b;
        if (!qz_in_next(&in, &b)) {
            if (!flush)
                return 0;
            if (st->lead) {
                st->lead = 0;
                if (qz_textdec_error(ctx, st, out,
                                     "incomplete EUC-KR sequence") < 0)
                    return -1;
            }
            return 0;
        }
        if (st->lead) {
            uint8_t leading = st->lead;
            st->lead = 0;
            uint32_t pointer = UINT32_MAX;
            if (b >= 0x41 && b <= 0xFE)
                pointer = (uint32_t)(leading - 0x81) * 190u +
                          (uint32_t)(b - 0x41);
            uint32_t cp = pointer != UINT32_MAX
                              ? qz_idx16_lookup(qz_idx_euc_kr,
                                                QZ_IDX_EUC_KR_SIZE, pointer)
                              : 0;
            if (cp) {
                if (qz_textdec_emit(ctx, st, out, cp) < 0)
                    return -1;
            } else {
                if (b < 0x80)
                    qz_in_restore1(&in, b);
                if (qz_textdec_error(ctx, st, out,
                                     "invalid EUC-KR sequence") < 0)
                    return -1;
            }
            continue;
        }
        if (b < 0x80) {
            if (qz_textdec_emit(ctx, st, out, b) < 0)
                return -1;
        } else if (b >= 0x81 && b <= 0xFE) {
            st->lead = b;
        } else {
            if (qz_textdec_error(ctx, st, out,
                                 "invalid EUC-KR byte") < 0)
                return -1;
        }
    }
}

static int qz_textdec_legacy(JSContext *ctx, qz_textdecoder_state_t *st,
                             qz_textbuf_t *out,
                             const uint8_t *data, size_t len, bool flush)
{
    switch (st->encoding) {
    case QZ_TEXT_ENC_X_USER_DEFINED:
        return qz_textdec_x_user_defined(ctx, st, out, data, len);
    case QZ_TEXT_ENC_GBK:
    case QZ_TEXT_ENC_GB18030:
        return qz_textdec_gb18030(ctx, st, out, data, len, flush);
    case QZ_TEXT_ENC_BIG5:
        return qz_textdec_big5(ctx, st, out, data, len, flush);
    case QZ_TEXT_ENC_EUC_JP:
        return qz_textdec_euc_jp(ctx, st, out, data, len, flush);
    case QZ_TEXT_ENC_ISO_2022_JP:
        return qz_textdec_iso2022jp(ctx, st, out, data, len, flush);
    case QZ_TEXT_ENC_SHIFT_JIS:
        return qz_textdec_shift_jis(ctx, st, out, data, len, flush);
    case QZ_TEXT_ENC_EUC_KR:
        return qz_textdec_euc_kr(ctx, st, out, data, len, flush);
    default:
        return qz_textdec_single_byte(ctx, st, out, data, len);
    }
}
#endif /* QZ_WITH_NONUTF_ENCODINGS */

static bool qz_text_has_class(JSValueConst v, JSClassID class_id)
{
    return class_id != 0 && JS_GetClassID(v) == class_id;
}

static JSValue qz_text_instance(JSContext *ctx, JSValueConst new_target,
                                JSClassID class_id)
{
    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto))
        return JS_EXCEPTION;
    if (!JS_IsObject(proto)) {
        JS_FreeValue(ctx, proto);
        proto = JS_GetClassProto(ctx, class_id);
        if (JS_IsException(proto))
            return JS_EXCEPTION;
    }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, class_id);
    JS_FreeValue(ctx, proto);
    return obj;
}

/* ---- TextEncoder ---- */

static JSValue js_qz_textencoder_ctor(JSContext *ctx, JSValueConst new_target,
                                      int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt)
        return JS_ThrowInternalError(ctx, "no qz runtime for TextEncoder");
    return qz_text_instance(ctx, new_target, rt->text_encoder_class_id);
}

static JSValue js_qz_textencoder_get_encoding(JSContext *ctx,
                                              JSValueConst this_val,
                                              int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || !qz_text_has_class(this_val, rt->text_encoder_class_id))
        return JS_ThrowTypeError(ctx, "invalid TextEncoder receiver");
    return JS_NewString(ctx, "utf-8");
}

static JSValue qz_textencoder_encode_string(JSContext *ctx,
                                            const uint16_t *units, size_t len)
{
    size_t out_len = 0;
    for (size_t i = 0; i < len; ) {
        uint16_t c = units[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len &&
            units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF) {
            out_len += 4;
            i += 2;
        } else if (c < 0x80) {
            out_len += 1;
            i++;
        } else if (c < 0x800) {
            out_len += 2;
            i++;
        } else {
            /* BMP non-ASCII or lone surrogate -> U+FFFD (3 bytes). */
            out_len += 3;
            i++;
        }
    }
    if (out_len == 0)
        return JS_NewUint8ArrayCopy(ctx, NULL, 0);

    uint8_t *out = (uint8_t *)js_malloc(ctx, out_len);
    if (!out)
        return JS_EXCEPTION;
    size_t o = 0;
    for (size_t i = 0; i < len; ) {
        uint16_t c = units[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len &&
            units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF) {
            uint32_t cp = 0x10000u + ((uint32_t)(c - 0xD800) << 10) +
                          (uint32_t)(units[i + 1] - 0xDC00);
            out[o++] = (uint8_t)(0xF0 | (cp >> 18));
            out[o++] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
            out[o++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (uint8_t)(0x80 | (cp & 0x3F));
            i += 2;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            out[o++] = 0xEF;
            out[o++] = 0xBF;
            out[o++] = 0xBD;
            i++;
        } else if (c < 0x80) {
            out[o++] = (uint8_t)c;
            i++;
        } else if (c < 0x800) {
            out[o++] = (uint8_t)(0xC0 | (c >> 6));
            out[o++] = (uint8_t)(0x80 | (c & 0x3F));
            i++;
        } else {
            out[o++] = (uint8_t)(0xE0 | (c >> 12));
            out[o++] = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
            out[o++] = (uint8_t)(0x80 | (c & 0x3F));
            i++;
        }
    }
    JSValue result = JS_NewUint8ArrayCopy(ctx, out, out_len);
    js_free(ctx, out);
    return result;
}

static JSValue js_qz_textencoder_encode(JSContext *ctx, JSValueConst this_val,
                                        int argc, JSValueConst *argv)
{
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || !qz_text_has_class(this_val, rt->text_encoder_class_id))
        return JS_ThrowTypeError(ctx, "invalid TextEncoder receiver");

    if (argc < 1 || JS_IsUndefined(argv[0]))
        return JS_NewUint8ArrayCopy(ctx, NULL, 0);

    size_t len = 0;
    const uint16_t *units = JS_ToCStringLenUTF16(ctx, &len, argv[0]);
    if (!units)
        return JS_EXCEPTION;
    JSValue result = qz_textencoder_encode_string(ctx, units, len);
    JS_FreeCStringUTF16(ctx, units);
    return result;
}

static JSValue js_qz_textencoder_encode_into(JSContext *ctx,
                                             JSValueConst this_val,
                                             int argc, JSValueConst *argv)
{
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || !qz_text_has_class(this_val, rt->text_encoder_class_id))
        return JS_ThrowTypeError(ctx, "invalid TextEncoder receiver");
    if (argc < 2)
        return JS_ThrowTypeError(ctx,
                                 "encodeInto requires 2 arguments");

    size_t src_len = 0;
    const uint16_t *units = JS_ToCStringLenUTF16(ctx, &src_len, argv[0]);
    if (!units)
        return JS_EXCEPTION;

    if (JS_IsUndefined(argv[1]) ||
        JS_GetTypedArrayType(argv[1]) != JS_TYPED_ARRAY_UINT8) {
        JS_FreeCStringUTF16(ctx, units);
        return JS_ThrowTypeError(ctx,
                                 "encodeInto destination must be a Uint8Array");
    }

    uint8_t *dst = NULL;
    size_t dst_len = 0;
    {
        size_t off = 0, blen = 0, bpe = 0;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[1], &off, &blen, &bpe);
        if (JS_IsException(ab)) {
            JSValue ex = JS_GetException(ctx);
            JS_FreeValue(ctx, ex);
        } else {
            size_t ablen = 0;
            uint8_t *base = JS_GetArrayBuffer(ctx, &ablen, ab);
            JS_FreeValue(ctx, ab);
            if (!base) {
                JSValue ex = JS_GetException(ctx);
                JS_FreeValue(ctx, ex);
            } else if (off <= ablen) {
                if (blen > ablen - off)
                    blen = ablen - off;
                dst = base + off;
                dst_len = blen;
            }
        }
    }

    size_t read = 0;
    size_t written = 0;
    size_t i = 0;
    while (i < src_len && written < dst_len) {
        uint16_t c = units[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < src_len &&
            units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF) {
            if (written + 4 > dst_len)
                break;
            uint32_t cp = 0x10000u + ((uint32_t)(c - 0xD800) << 10) +
                          (uint32_t)(units[i + 1] - 0xDC00);
            dst[written++] = (uint8_t)(0xF0 | (cp >> 18));
            dst[written++] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
            dst[written++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            dst[written++] = (uint8_t)(0x80 | (cp & 0x3F));
            i += 2;
            read += 2;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            if (written + 3 > dst_len)
                break;
            dst[written++] = 0xEF;
            dst[written++] = 0xBF;
            dst[written++] = 0xBD;
            i++;
            read++;
        } else if (c < 0x80) {
            if (written + 1 > dst_len)
                break;
            dst[written++] = (uint8_t)c;
            i++;
            read++;
        } else if (c < 0x800) {
            if (written + 2 > dst_len)
                break;
            dst[written++] = (uint8_t)(0xC0 | (c >> 6));
            dst[written++] = (uint8_t)(0x80 | (c & 0x3F));
            i++;
            read++;
        } else {
            if (written + 3 > dst_len)
                break;
            dst[written++] = (uint8_t)(0xE0 | (c >> 12));
            dst[written++] = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
            dst[written++] = (uint8_t)(0x80 | (c & 0x3F));
            i++;
            read++;
        }
    }
    JS_FreeCStringUTF16(ctx, units);

    JSValue result = JS_NewObject(ctx);
    if (JS_IsException(result))
        return result;
    JS_SetPropertyStr(ctx, result, "read", JS_NewUint32(ctx, (uint32_t)read));
    JS_SetPropertyStr(ctx, result, "written",
                      JS_NewUint32(ctx, (uint32_t)written));
    return result;
}

/* ---- TextDecoder ---- */

static void js_qz_textdecoder_finalizer(JSRuntime *jsrt, JSValue val)
{
    qz_t *rt = qz_get_rt_from_jsrt(jsrt);
    if (!rt)
        return;
    qz_textdecoder_state_t *st =
        (qz_textdecoder_state_t *)JS_GetOpaque(val,
                                               rt->text_decoder_class_id);
    if (st)
        js_free_rt(jsrt, st);
}

static qz_textdecoder_state_t *qz_textdecoder_state(JSContext *ctx,
                                                    JSValueConst this_val)
{
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || !qz_text_has_class(this_val, rt->text_decoder_class_id)) {
        JS_ThrowTypeError(ctx, "invalid TextDecoder receiver");
        return NULL;
    }
    qz_textdecoder_state_t *st =
        (qz_textdecoder_state_t *)JS_GetOpaque(this_val,
                                               rt->text_decoder_class_id);
    if (!st) {
        JS_ThrowTypeError(ctx, "invalid TextDecoder receiver");
        return NULL;
    }
    return st;
}

static int qz_read_bool_member(JSContext *ctx, JSValueConst dict,
                               const char *name, bool *out)
{
    JSValue v = JS_GetPropertyStr(ctx, dict, name);
    if (JS_IsException(v))
        return -1;
    int b = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (b < 0)
        return -1;
    *out = (b != 0);
    return 0;
}

static bool qz_is_buffer_source(JSContext *ctx, JSValueConst v)
{
    if (JS_IsArrayBuffer(v) || JS_IsDataView(v))
        return true;
    if (JS_GetTypedArrayType(v) >= 0)
        return true;
    size_t len = 0;
    uint8_t *p = JS_GetArrayBuffer(ctx, &len, v);
    if (p)
        return true;
    JSValue ex = JS_GetException(ctx);
    JS_FreeValue(ctx, ex);
    return false;
}

static void qz_get_buffer_source_bytes(JSContext *ctx, JSValueConst input,
                                       const uint8_t **out_data,
                                       size_t *out_len)
{
    *out_data = NULL;
    *out_len = 0;

    if (JS_IsArrayBuffer(input)) {
        size_t len = 0;
        uint8_t *p = JS_GetArrayBuffer(ctx, &len, input);
        if (!p) {
            JSValue ex = JS_GetException(ctx);
            JS_FreeValue(ctx, ex);
            return;
        }
        *out_data = p;
        *out_len = len;
        return;
    }

    if (JS_GetTypedArrayType(input) >= 0) {
        size_t off = 0, blen = 0, bpe = 0;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, input, &off, &blen, &bpe);
        if (JS_IsException(ab)) {
            JSValue ex = JS_GetException(ctx);
            JS_FreeValue(ctx, ex);
            return;
        }
        size_t ablen = 0;
        uint8_t *base = JS_GetArrayBuffer(ctx, &ablen, ab);
        JS_FreeValue(ctx, ab);
        if (!base) {
            JSValue ex = JS_GetException(ctx);
            JS_FreeValue(ctx, ex);
            return;
        }
        if (off <= ablen) {
            if (blen > ablen - off)
                blen = ablen - off;
            *out_data = base + off;
            *out_len = blen;
        }
        return;
    }

    if (JS_IsDataView(input)) {
        JSValue bufv = JS_GetPropertyStr(ctx, input, "buffer");
        JSValue offv = JS_GetPropertyStr(ctx, input, "byteOffset");
        JSValue lenv = JS_GetPropertyStr(ctx, input, "byteLength");
        if (JS_IsException(bufv) || JS_IsException(offv) ||
            JS_IsException(lenv)) {
            JS_FreeValue(ctx, bufv);
            JS_FreeValue(ctx, offv);
            JS_FreeValue(ctx, lenv);
            JSValue ex = JS_GetException(ctx);
            JS_FreeValue(ctx, ex);
            return;
        }
        uint32_t off = 0, blen = 0;
        if (JS_ToUint32(ctx, &off, offv) < 0 ||
            JS_ToUint32(ctx, &blen, lenv) < 0) {
            JS_FreeValue(ctx, bufv);
            JS_FreeValue(ctx, offv);
            JS_FreeValue(ctx, lenv);
            JSValue ex = JS_GetException(ctx);
            JS_FreeValue(ctx, ex);
            return;
        }
        JS_FreeValue(ctx, offv);
        JS_FreeValue(ctx, lenv);
        size_t ablen = 0;
        uint8_t *base = JS_GetArrayBuffer(ctx, &ablen, bufv);
        JS_FreeValue(ctx, bufv);
        if (!base) {
            JSValue ex = JS_GetException(ctx);
            JS_FreeValue(ctx, ex);
            return;
        }
        if ((size_t)off <= ablen) {
            size_t avail = ablen - (size_t)off;
            if ((size_t)blen > avail)
                blen = (uint32_t)avail;
            *out_data = base + off;
            *out_len = blen;
        }
        return;
    }

    /* SharedArrayBuffer fallback. */
    size_t len = 0;
    uint8_t *p = JS_GetArrayBuffer(ctx, &len, input);
    if (!p) {
        JSValue ex = JS_GetException(ctx);
        JS_FreeValue(ctx, ex);
        return;
    }
    *out_data = p;
    *out_len = len;
}

static JSValue js_qz_textdecoder_ctor(JSContext *ctx, JSValueConst new_target,
                                      int argc, JSValueConst *argv)
{
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt)
        return JS_ThrowInternalError(ctx, "no qz runtime for TextDecoder");

    /* WebIDL conversion order: label first, then options dictionary. */
    const char *label = "utf-8";
    const char *label_alloc = NULL;
    size_t label_len = 5;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        label_alloc = JS_ToCStringLen(ctx, &label_len, argv[0]);
        if (!label_alloc)
            return JS_EXCEPTION;
        label = label_alloc;
    }

    bool fatal = false;
    bool ignore_bom = false;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (!JS_IsObject(argv[1])) {
            if (label_alloc)
                JS_FreeCString(ctx, label_alloc);
            return JS_ThrowTypeError(ctx,
                                     "TextDecoder options must be an object");
        }
        if (qz_read_bool_member(ctx, argv[1], "fatal", &fatal) < 0 ||
            qz_read_bool_member(ctx, argv[1], "ignoreBOM", &ignore_bom) < 0) {
            if (label_alloc)
                JS_FreeCString(ctx, label_alloc);
            return JS_EXCEPTION;
        }
    }

    qz_text_encoding_id_t enc;
    bool ok = qz_text_resolve_label(label, label_len, &enc);
    if (label_alloc)
        JS_FreeCString(ctx, label_alloc);
    if (!ok) {
        return JS_ThrowRangeError(ctx,
                                  "TextDecoder: unsupported encoding label");
    }

    JSValue obj = qz_text_instance(ctx, new_target,
                                   rt->text_decoder_class_id);
    if (JS_IsException(obj))
        return obj;

    qz_textdecoder_state_t *st =
        (qz_textdecoder_state_t *)js_malloc(ctx, sizeof(*st));
    if (!st) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    memset(st, 0, sizeof(*st));
    st->encoding = enc;
    st->fatal = fatal;
    st->ignore_bom = ignore_bom;
    st->do_not_flush = false;
    qz_textdecoder_reset_codec(st);
    if (JS_SetOpaque(obj, st) < 0) {
        js_free(ctx, st);
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx,
                                     "failed to attach TextDecoder state");
    }
    return obj;
}

static JSValue js_qz_textdecoder_get_encoding(JSContext *ctx,
                                              JSValueConst this_val,
                                              int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    qz_textdecoder_state_t *st = qz_textdecoder_state(ctx, this_val);
    if (!st)
        return JS_EXCEPTION;
    return JS_NewString(ctx, qz_text_encoding_name(st->encoding));
}

static JSValue js_qz_textdecoder_get_fatal(JSContext *ctx,
                                           JSValueConst this_val,
                                           int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    qz_textdecoder_state_t *st = qz_textdecoder_state(ctx, this_val);
    if (!st)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, st->fatal);
}

static JSValue js_qz_textdecoder_get_ignore_bom(JSContext *ctx,
                                                JSValueConst this_val,
                                                int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    qz_textdecoder_state_t *st = qz_textdecoder_state(ctx, this_val);
    if (!st)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, st->ignore_bom);
}

static JSValue js_qz_textdecoder_decode(JSContext *ctx, JSValueConst this_val,
                                        int argc, JSValueConst *argv)
{
    qz_textdecoder_state_t *st = qz_textdecoder_state(ctx, this_val);
    if (!st)
        return JS_EXCEPTION;

    /* WebIDL argument conversion: input first (validate class only), then
     * options dictionary. The byte view is materialized only after options
     * conversion so getters that detach the buffer take effect. */
    bool has_input = argc >= 1 && !JS_IsUndefined(argv[0]) &&
                     !JS_IsNull(argv[0]);
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !has_input)
        return JS_ThrowTypeError(
            ctx, "TextDecoder.decode: input must be an ArrayBuffer "
                 "or ArrayBufferView");
    if (has_input && !qz_is_buffer_source(ctx, argv[0]))
        return JS_ThrowTypeError(
            ctx, "TextDecoder.decode: input must be an ArrayBuffer "
                 "or ArrayBufferView");

    bool stream = false;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (!JS_IsObject(argv[1]))
            return JS_ThrowTypeError(
                ctx, "TextDecoder.decode: options must be an object");
        if (qz_read_bool_member(ctx, argv[1], "stream", &stream) < 0)
            return JS_EXCEPTION;
    }

    const uint8_t *bytes = NULL;
    size_t bytes_len = 0;
    if (has_input)
        qz_get_buffer_source_bytes(ctx, argv[0], &bytes, &bytes_len);

    if (!st->do_not_flush)
        qz_textdecoder_reset_codec(st);
    st->do_not_flush = stream;

    qz_textbuf_t out = { NULL, 0, 0 };
    int rc = 0;

    if (st->encoding == QZ_TEXT_ENC_UTF_8) {
        for (size_t i = 0; i < bytes_len; i++) {
            if (qz_textdec_utf8_byte(ctx, st, &out, bytes[i]) < 0) {
                rc = -1;
                break;
            }
        }
        if (rc == 0 && !stream && st->u8_mid) {
            st->u8_mid = false;
            st->u8_needed = 0;
            st->u8_seen = 0;
            st->u8_lower = 0x80;
            st->u8_upper = 0xBF;
            st->u8_cp = 0;
            if (qz_textdec_error(ctx, st, &out,
                                 "incomplete UTF-8 sequence") < 0)
                rc = -1;
        }
    } else if (st->encoding == QZ_TEXT_ENC_UTF_16LE ||
               st->encoding == QZ_TEXT_ENC_UTF_16BE) {
        for (size_t i = 0; i < bytes_len && rc == 0; i++) {
            uint8_t b = bytes[i];
            if (!st->u16_have_byte) {
                st->u16_byte = b;
                st->u16_have_byte = true;
            } else {
                uint16_t u;
                if (st->encoding == QZ_TEXT_ENC_UTF_16LE)
                    u = (uint16_t)((uint16_t)st->u16_byte | ((uint16_t)b << 8));
                else
                    u = (uint16_t)(((uint16_t)st->u16_byte << 8) | (uint16_t)b);
                st->u16_have_byte = false;
                if (qz_textdec_utf16_unit(ctx, st, &out, u) < 0)
                    rc = -1;
            }
        }
        if (rc == 0 && !stream &&
            (st->u16_have_byte || st->u16_have_high)) {
            st->u16_have_byte = false;
            st->u16_have_high = false;
            st->u16_byte = 0;
            st->u16_high = 0;
            if (qz_textdec_error(ctx, st, &out,
                                 "incomplete UTF-16 sequence") < 0)
                rc = -1;
        }
#if QZ_WITH_NONUTF_ENCODINGS
    } else {
        rc = qz_textdec_legacy(ctx, st, &out, bytes, bytes_len, !stream);
    }
#else
    }
#endif

    if (rc < 0) {
        qz_textdecoder_reset_codec(st);
        st->do_not_flush = false;
        if (out.data)
            js_free(ctx, out.data);
        return JS_EXCEPTION;
    }

    JSValue result = JS_NewStringLen(
        ctx, out.data ? (const char *)out.data : "", out.len);
    if (out.data)
        js_free(ctx, out.data);
    return result;
}

static int qz_text_encoding_register_classes(qz_t *rt, JSContext *ctx)
{
    JSRuntime *jsrt = JS_GetRuntime(ctx);
    if (rt->text_encoder_class_id == 0) {
        JS_NewClassID(jsrt, &rt->text_encoder_class_id);
        JSClassDef def = {
            .class_name = "TextEncoder",
            .finalizer = NULL,
        };
        if (JS_NewClass(jsrt, rt->text_encoder_class_id, &def) < 0)
            return -1;
    }
    if (rt->text_decoder_class_id == 0) {
        JS_NewClassID(jsrt, &rt->text_decoder_class_id);
        JSClassDef def = {
            .class_name = "TextDecoder",
            .finalizer = js_qz_textdecoder_finalizer,
        };
        if (JS_NewClass(jsrt, rt->text_decoder_class_id, &def) < 0)
            return -1;
    }
    return 0;
}

static int qz_define_method(JSContext *ctx, JSValueConst proto,
                            const char *name, JSCFunction *fn, int length)
{
    return JS_DefinePropertyValueStr(
        ctx, proto, name,
        JS_NewCFunction2(ctx, fn, name, length, JS_CFUNC_generic, 0),
        JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
}

static int qz_define_getter(JSContext *ctx, JSValueConst proto,
                            const char *name, JSCFunction *fn)
{
    JSAtom atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL)
        return -1;
    int r = JS_DefinePropertyGetSet(
        ctx, proto, atom,
        JS_NewCFunction2(ctx, fn, name, 0, JS_CFUNC_generic, 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE);
    JS_FreeAtom(ctx, atom);
    return r;
}

void qz_text_encoding_init(JSContext *ctx)
{
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt)
        return;
    if (qz_text_encoding_register_classes(rt, ctx) < 0)
        return;

    JSValue global = JS_GetGlobalObject(ctx);
    if (JS_IsException(global))
        return;

    /* TextEncoder */
    JSValue enc_proto = JS_NewObject(ctx);
    if (JS_IsException(enc_proto)) {
        JS_FreeValue(ctx, global);
        return;
    }
    JS_SetClassProto(ctx, rt->text_encoder_class_id,
                     JS_DupValue(ctx, enc_proto));
    qz_define_getter(ctx, enc_proto, "encoding",
                     js_qz_textencoder_get_encoding);
    qz_define_method(ctx, enc_proto, "encode",
                     js_qz_textencoder_encode, 0);
    qz_define_method(ctx, enc_proto, "encodeInto",
                     js_qz_textencoder_encode_into, 2);
    JSValue enc_ctor = JS_NewCFunction2(ctx, js_qz_textencoder_ctor,
                                        "TextEncoder", 0,
                                        JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, enc_ctor, enc_proto);
    JS_DefinePropertyValueStr(ctx, global, "TextEncoder", enc_ctor,
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, enc_proto);

    /* TextDecoder */
    JSValue dec_proto = JS_NewObject(ctx);
    if (JS_IsException(dec_proto)) {
        JS_FreeValue(ctx, global);
        return;
    }
    JS_SetClassProto(ctx, rt->text_decoder_class_id,
                     JS_DupValue(ctx, dec_proto));
    qz_define_getter(ctx, dec_proto, "encoding",
                     js_qz_textdecoder_get_encoding);
    qz_define_getter(ctx, dec_proto, "fatal",
                     js_qz_textdecoder_get_fatal);
    qz_define_getter(ctx, dec_proto, "ignoreBOM",
                     js_qz_textdecoder_get_ignore_bom);
    qz_define_method(ctx, dec_proto, "decode",
                     js_qz_textdecoder_decode, 0);
    JSValue dec_ctor = JS_NewCFunction2(ctx, js_qz_textdecoder_ctor,
                                        "TextDecoder", 0,
                                        JS_CFUNC_constructor, 0);
    JS_SetConstructor(ctx, dec_ctor, dec_proto);
    JS_DefinePropertyValueStr(ctx, global, "TextDecoder", dec_ctor,
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, dec_proto);

    JS_FreeValue(ctx, global);
}
