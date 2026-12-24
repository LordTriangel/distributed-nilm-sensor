/* Umsetzung in web.c: nur %s %c %d %u %% mit Breite und führender Null */
#ifndef WEB_STDIO_H
#define WEB_STDIO_H

#include <stddef.h>

int snprintf(char *d, size_t len, const char *f, ...);

#endif /* WEB_STDIO_H */
