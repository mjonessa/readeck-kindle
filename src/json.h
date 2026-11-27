/* Tiny JSON DOM parser + string-buffer writer. Enough for the Readeck API. */
#ifndef RK_JSON_H
#define RK_JSON_H

#include <stdbool.h>
#include <stddef.h>

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype;

typedef struct jval {
	jtype        type;
	char*        key;   /* set when this value is an object member */
	char*        str;   /* J_STR */
	double       num;   /* J_NUM */
	bool         b;     /* J_BOOL */
	struct jval* child; /* J_ARR / J_OBJ: first element */
	struct jval* next;  /* sibling */
} jval;

jval*       json_parse(const char* text);
void        json_free(jval* v);
jval*       json_get(const jval* obj, const char* key);
const char* json_str(const jval* obj, const char* key, const char* def);
double      json_num(const jval* obj, const char* key, double def);
bool        json_bool(const jval* obj, const char* key, bool def);

/* Growable string buffer */
typedef struct {
	char*  s;
	size_t len, cap;
} sbuf;

void sb_init(sbuf* b);
void sb_free(sbuf* b);
void sb_putc(sbuf* b, char c);
void sb_puts(sbuf* b, const char* s);
void sb_putn(sbuf* b, const char* s, size_t n);
void sb_printf(sbuf* b, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void sb_json_str(sbuf* b, const char* s); /* writes a quoted, escaped JSON string */

char* read_file(const char* path, size_t* len_out);
int   write_file_atomic(const char* path, const char* data, size_t len);

#endif
