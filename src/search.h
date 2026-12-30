/* Search the articles on the Kindle: titles, sites, labels, notes and the text itself */
#ifndef RK_SEARCH_H
#define RK_SEARCH_H

#include "html.h"
#include "store.h"

#define SEARCH_WORDS 8

typedef struct {
	char w[SEARCH_WORDS][64]; /* folded; an article has to have all of them, anywhere */
	int  n;
} search_query;

typedef struct {
	uint32_t block, off;
	char     snippet[200]; /* the words around it */
} search_hit;

/* Case, accents, and raised or lowered digits don't matter. False when there's nothing to look for. */
bool search_parse(const char* text, search_query* q);

/* Does the article match? snippet gets the first place in its text, "" if only the title etc. do. */
bool search_item(const rk_store* s, const rk_item* it, const search_query* q, char* snippet, size_t n);

/* Where a document has any of the words, in order, one for each stretch of about a line */
size_t search_doc(const doc* d, const search_query* q, search_hit* out, size_t max);

#endif
