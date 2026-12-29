/* Small read-only JSON tree. Strings point into the parsed buffer. */
typedef struct J J;
struct J {
	char t;            /* o a s n (number, true, false, null) */
	const char *k, *s; /* key in parent object; value of s and n */
	J *kid, *next;
};
typedef struct Block Block;
struct Block { Block *next; int n; J j[1024]; };

J *jparse(char *buf, Block **mem);           /* modifies buf; NULL on error */
void jfree(Block *mem);
J *jget(J *j, const char *path);             /* "a.b.0.c" */
const char *jstr(J *j, const char *path);    /* NULL when missing */
