#include <stdlib.h>
#include <string.h>
#include "json.h"

typedef struct { char *p; Block **mem; int depth; } P;

static J *
node(P *p, char t)
{
	Block *b = *p->mem;
	if (!b || b->n == 1024) {
		if (!(b = malloc(sizeof *b)))
			return NULL;
		b->next = *p->mem;
		b->n = 0;
		*p->mem = b;
	}
	J *j = &b->j[b->n++];
	memset(j, 0, sizeof *j);
	j->t = t;
	return j;
}

static void
ws(P *p)
{
	while (*p->p == ' ' || *p->p == '\n' || *p->p == '\t' || *p->p == '\r')
		p->p++;
}

static int
hex4(const char *s)
{
	int v = 0;
	for (int i = 0; i < 4; i++) {
		char c = s[i];
		v <<= 4;
		if (c >= '0' && c <= '9') v |= c - '0';
		else if ((c | 32) >= 'a' && (c | 32) <= 'f') v |= (c | 32) - 'a' + 10;
		else return -1;
	}
	return v;
}

/* p->p is on the opening quote; unescapes in place */
static char *
string(P *p)
{
	char *s = ++p->p, *w = s;
	for (;;) {
		char c = *p->p++;
		if (!c)
			return NULL;
		if (c == '"')
			break;
		if (c != '\\') {
			*w++ = c;
			continue;
		}
		c = *p->p++;
		switch (c) {
		case 0: return NULL;
		case 'n': *w++ = '\n'; break;
		case 't': *w++ = '\t'; break;
		case 'r': *w++ = '\r'; break;
		case 'b': case 'f': break;
		case 'u': {
			long u = hex4(p->p);
			if (u < 0)
				return NULL;
			p->p += 4;
			if (u >= 0xd800 && u < 0xdc00 && p->p[0] == '\\' && p->p[1] == 'u') {
				int lo = hex4(p->p + 2);
				if (lo >= 0xdc00 && lo < 0xe000) {
					u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
					p->p += 6;
				}
			}
			if (u == 0 || (u >= 0xd800 && u < 0xe000))
				u = 0xfffd;
			if (u < 0x80) *w++ = u;
			else if (u < 0x800) {
				*w++ = 0xc0 | u >> 6; *w++ = 0x80 | (u & 63);
			} else if (u < 0x10000) {
				*w++ = 0xe0 | u >> 12; *w++ = 0x80 | (u >> 6 & 63);
				*w++ = 0x80 | (u & 63);
			} else {
				*w++ = 0xf0 | u >> 18; *w++ = 0x80 | (u >> 12 & 63);
				*w++ = 0x80 | (u >> 6 & 63); *w++ = 0x80 | (u & 63);
			}
			break;
		}
		default: *w++ = c;
		}
	}
	*w = 0;
	return s;
}

static J *
value(P *p)
{
	ws(p);
	char c = *p->p;
	if (c == '"') {
		J *j = node(p, 's');
		return j && (j->s = string(p)) ? j : NULL;
	}
	if (c == '{' || c == '[') {
		char end = c == '{' ? '}' : ']';
		J *j = node(p, c == '{' ? 'o' : 'a'), **tail;
		if (!j || ++p->depth > 400)
			return NULL;
		tail = &j->kid;
		p->p++;
		ws(p);
		while (*p->p != end) {
			char *k = NULL;
			if (c == '{') {
				if (*p->p != '"' || !(k = string(p)))
					return NULL;
				ws(p);
				if (*p->p++ != ':')
					return NULL;
			}
			J *v = value(p);
			if (!v)
				return NULL;
			v->k = k;
			*tail = v;
			tail = &v->next;
			ws(p);
			if (*p->p == ',') {
				p->p++;
				ws(p);
			} else if (*p->p != end)
				return NULL;
		}
		p->p++;
		p->depth--;
		return j;
	}
	/* number or literal: shift it one byte left to make room for the NUL.
	 * The byte before it is always a consumed ':', ',', '[' or space. */
	char *s = p->p;
	size_t n = strspn(s, "+-.0123456789abcdefghijklmnopqrstuvwxyzE");
	if (!n)
		return NULL;
	J *j = node(p, 'n');
	if (!j)
		return NULL;
	p->p += n;
	memmove(s - 1, s, n);
	s[n - 1] = 0;
	j->s = s - 1;
	return j;
}

J *
jparse(char *buf, Block **mem)
{
	P p = { buf, mem, 0 };
	*mem = NULL;
	ws(&p);
	return *p.p == '{' || *p.p == '[' ? value(&p) : NULL;
}

void
jfree(Block *b)
{
	while (b) {
		Block *n = b->next;
		free(b);
		b = n;
	}
}

J *
jget(J *j, const char *path)
{
	while (j && *path) {
		size_t n = strcspn(path, ".");
		if (j->t == 'a') {
			int i = atoi(path);
			for (j = j->kid; j && i--; j = j->next);
		} else {
			for (j = j->kid; j; j = j->next)
				if (j->k && !strncmp(j->k, path, n) && !j->k[n])
					break;
		}
		path += n;
		if (*path == '.')
			path++;
	}
	return j;
}

const char *
jstr(J *j, const char *path)
{
	j = jget(j, path);
	return j ? j->s : NULL;
}
