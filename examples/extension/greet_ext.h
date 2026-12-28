/* qzjs — extension example: greet_ext declaration
 * context.c references &greet_ext when expanding the QZ_EXTENSIONS table, so
 * this extern declaration must be visible (force pre-included into the qzjs
 * library compilation via -DQZ_EXTRA_HEADERS). */
#ifndef QZJS_GREET_EXT_H
#define QZJS_GREET_EXT_H

#include <qzjs/qzjs.h>

extern qz_ext_t greet_ext;

#endif
