/* Looks words up in StarDict dictionaries (.ifo, .idx, .dict or .dict.dz, .syn) */
#ifndef RK_DICT_H
#define RK_DICT_H

#include <stddef.h>

/* What the dictionaries under these folders say about a word, as HTML; free it. NULL if none has it.
 * Case doesn't matter, and English endings are taken off when the word itself isn't there.
 * found: how many dictionaries there were to look in. */
char* dict_define(const char* const* dirs, int ndirs, const char* word, int* found);

/* Raw deflate data into out. Stops at the end of the input too, as each piece of a .dz file does.
 * Returns the bytes written, or -1 for broken data. */
long dict_inflate(const unsigned char* in, size_t n, unsigned char* out, size_t cap);

#endif
