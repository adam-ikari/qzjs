#ifndef QZ_EXT_TEXTCODEC_H
#define QZ_EXT_TEXTCODEC_H

#include "qzjs/qzjs.h"

/* TextCodec extension — native UTF-8 encode/decode and Base64.
 *
 * qz_text_encoding_init() installs the native TextEncoder/TextDecoder
 * globals. UTF-8 and UTF-16 are always available; other (non-UTF) encodings
 * are gated by QZ_WITH_NONUTF_ENCODINGS (default OFF).
 *
 * When compiled with QZ_WITH_TEXTCODEC, the extension also registers
 * pal.nativeEncodeUtf8, pal.nativeBtoa, and pal.nativeAtob on the JS pal
 * object for the atob/btoa HTTP glue.
 */

#include <quickjs.h>

void qz_text_encoding_init(JSContext *ctx);

extern const qz_ext_t qz_textcodec_ext;

#endif /* QZ_EXT_TEXTCODEC_H */
