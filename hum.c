/* hum: YouTube Music in a terminal. See LICENSE for copyright. */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <locale.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include <curl/curl.h>
#include <mpv/client.h>

#include "json.h"

#define LEN(a)    (sizeof(a) / sizeof *(a))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(x, lo, hi) MAX(lo, MIN(x, hi))

#ifndef API
#define API "https://youtubei.googleapis.com/youtubei/v1/"
#endif
/* Ask for the stream with a single request, through a client that needs neither
 * token nor script and that yt-dlp uses by default anyway. Its full routine
 * takes about six requests; hum falls back to it when this finds nothing. */
#ifndef QUICK
#define QUICK "youtube:player_client=visionos;player_skip=webpage,configs,initial_data,js"
#endif
#define WATCH "https://www.youtube.com/watch?v="

enum { Norm, Bold, Dim, Faint, Heading, Accent, AccentB, Error };   /* styles */
enum { SelBg = 0x40, VisBg = 0x80, StyleMask = 0x3f };
enum { ZCmd, ZRow, ZNext, ZBar, ZFilter, ZSug };              /* what a click hits */
enum { SideOff, SideQueue, SideLyrics, SideLast };
enum { Home, Search, Queue, Library, Lyrics, NTab };
enum { Head, Song, Page, File, Info };                     /* item kinds */
enum { RepOff, RepAll, RepOne };
enum { JPage, JCont, JRadio, JSuggest, JLyrics, JResolve, JDownload, JOpen };
enum { ThenShow, ThenAppend, ThenNext, ThenPlay };

typedef struct { const char *seq, *cmd; } Key;

typedef struct {
	int kind;
	char *id;                /* video id, browse id or file path */
	char *title, *artist, *album, *dur;
	char *aid, *bid;         /* browse ids of artist and album */
	char *par;               /* browse params */
} Item;

typedef struct { Item *v; int n, cap; } List;

typedef struct {
	int id, sel, top, loading, whole;
	char *title, *sub, *browse, *par, *query, *file, *cont, *err;
	List l;
} View;

typedef struct { long ms; char *s; } Line;

typedef struct {                 /* work for a thread, then its result */
	int type, view, then;
	char *a, *b;
	List l;
	char *title, *sub, *cont, *err, *out;
	Line *ly;
	int nly;
} Job;

typedef struct { char s[20]; uint8_t n, w, st; } Cell;

typedef struct { int y, x, w, kind, arg; const char *cmd; } Zone;   /* clickable */

typedef struct { const char *name; void (*fn)(const char *); const char *help; } Cmd;

#include "config.h"
#ifndef CACHEMB                  /* a config.h from before 0.2.0 */
#define CACHEMB 1024
#endif

/* state */
static View *tabs[NTab][24];
static int depth[NTab];
static int tab, vid = 1, count, visual = -1, filter;
static List fav, reg, undo;
static int undocur, undoset;

static int cur = -1, gone;       /* queue index of the track; gone: was removed */
static Item now;                 /* what is playing, independent of the queue */
static int hasnow, loaded, paused, buffering, muted, repeat, fails, wantnext, radioing;
static double pos, dur, startpos, askedpos;   /* askedpos: startpos given to mpv */
static float speed = 1;
static char *lookid;             /* song waited for right now */
static char *preid;              /* song last looked up ahead of time */
static struct { char *id, *url, *ua; time_t at; } links[64];   /* streams already looked up */
static long loadat, lastlook, playedat;  /* ms: put off lookup, last lookup, track began */
static time_t sleepat, botat;  /* botat: when YouTube last asked for a bot check */
static time_t fullat;            /* when only the full lookup last worked */
static char *keepid;             /* song last written to the cache */
static int keeping;              /* mpv is writing it */
static int usedpre, prebusy;

static Line *ly;
static int nly, lytimed, lyoff;
static char *lyid, *lyerr;
static int lybusy;

static int prompting;            /* ':' '/' 'y' or 0 */
static char input[512], pend[32], findstr[256], msg[512], mpverr[256];
static int msgerr, findorig, sugsel = -1, sugbusy, sugdirty;
static List sug;
static void (*confirmed)(void);

static mpv_handle *mpv;
static int wake[2], fifofd = -1;
static char *datadir, *rundir, *cachedir;
static struct termios origtio;
static int rawmode, running = 1, spin;
static volatile sig_atomic_t resized = 1, quitsig;

static Cell *scr, *old;
static int W, H;

enum { KEEP = 1 };               /* mpv reply to dump-cache */

static Zone zones[512];           /* rebuilt by every draw */
static int nzones, mouse = 1, pressrow = -1;
static double dragpos = -1;       /* progress bar being dragged */

static void run(const char *);
static void play(int, double);
static void needlyrics(void);
static void die(const char *, ...);

/* ---- small helpers ---- */

static void *
ck(void *p)
{
	if (!p)
		die("out of memory");
	return p;
}

static char *sdup(const char *s) { return s ? ck(strdup(s)) : NULL; }
static const char *S(const char *s) { return s ? s : ""; }
static int eq(const char *a, const char *b) { return a && b && !strcmp(a, b); }
static int starts(const char *s, const char *p) { return s && !strncmp(s, p, strlen(p)); }

static char *
fmt(const char *f, ...)
{
	va_list ap;
	char *s;
	va_start(ap, f);
	if (vasprintf(&s, f, ap) < 0)
		s = NULL;
	va_end(ap);
	return ck(s);
}

static void
set(char **p, char *s)
{
	free(*p);
	*p = s;
}

static void
cat(char **p, const char *s)
{
	size_t a = *p ? strlen(*p) : 0, b = strlen(s);
	*p = ck(realloc(*p, a + b + 1));
	memcpy(*p + a, s, b + 1);
}

static void
say(int err, const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	vsnprintf(msg, sizeof msg, f, ap);
	va_end(ap);
	msgerr = err;
}

static void
itemfree(Item *i)
{
	free(i->id); free(i->title); free(i->artist); free(i->album);
	free(i->dur); free(i->aid); free(i->bid); free(i->par);
	memset(i, 0, sizeof *i);
}

static Item
itemdup(const Item *i)
{
	return (Item){ i->kind, sdup(i->id), sdup(i->title), sdup(i->artist), sdup(i->album),
		sdup(i->dur), sdup(i->aid), sdup(i->bid), sdup(i->par) };
}

static void
insert(List *l, int at, Item i)          /* takes ownership of i */
{
	if (l->n == l->cap)
		l->v = ck(realloc(l->v, (l->cap = l->cap ? l->cap * 2 : 32) * sizeof *l->v));
	memmove(l->v + at + 1, l->v + at, (l->n - at) * sizeof *l->v);
	l->v[at] = i;
	l->n++;
}

static void push(List *l, Item i) { insert(l, l->n, i); }

static void
removeat(List *l, int at)
{
	itemfree(&l->v[at]);
	memmove(l->v + at, l->v + at + 1, (--l->n - at) * sizeof *l->v);
}

static void
listfree(List *l)
{
	while (l->n)
		itemfree(&l->v[--l->n]);
	free(l->v);
	memset(l, 0, sizeof *l);
}

static List
listdup(const List *l)
{
	List r = {0};
	for (int i = 0; i < l->n; i++)
		push(&r, itemdup(&l->v[i]));
	return r;
}

static int
indexof(const List *l, const char *id)
{
	for (int i = 0; i < l->n; i++)
		if (eq(l->v[i].id, id))
			return i;
	return -1;
}

static View *top(void) { return depth[tab] ? tabs[tab][depth[tab] - 1] : NULL; }
static View *queue(void) { return tabs[Queue][0]; }
#define Q (queue()->l)

static View *
findview(int id)
{
	for (int t = 0; t < NTab; t++)
		for (int i = 0; i < depth[t]; i++)
			if (tabs[t][i]->id == id)
				return tabs[t][i];
	return NULL;
}

/* ---- files: one song per line, tab separated ---- */

static char *
expand(const char *p)
{
	return p[0] == '~' && (p[1] == '/' || !p[1]) ? fmt("%s%s", S(getenv("HOME")), p + 1) : sdup(p);
}

static void
mkdirs(const char *path)
{
	char *p = sdup(path);
	for (char *s = p + 1; *s; s++)
		if (*s == '/') {
			*s = 0;
			mkdir(p, 0755);
			*s = '/';
		}
	mkdir(p, 0755);
	free(p);
}

static void
putsong(FILE *f, const Item *i)
{
	const char *c[] = { i->id, i->title, i->artist, i->album, i->dur, i->aid, i->bid };
	for (size_t k = 0; k < LEN(c); k++) {
		if (k)
			putc('\t', f);
		for (const char *s = S(c[k]); *s; s++)
			putc((unsigned char)*s < ' ' ? ' ' : *s, f);
	}
	putc('\n', f);
}

static int
savelist(const char *path, const List *l)
{
	char *tmp = fmt("%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	int ok = 0;
	if (f) {
		for (int i = 0; i < l->n; i++)
			if (l->v[i].kind == Song)
				putsong(f, &l->v[i]);
		ok = !ferror(f);
		ok = !fclose(f) && ok && !rename(tmp, path);
	}
	if (!ok)
		say(1, "can't save %s: %s", path, strerror(errno));
	free(tmp);
	return ok;
}

static List
loadlist(const char *path)
{
	List l = {0};
	FILE *f = fopen(path, "r");
	char *line = NULL;
	size_t cap = 0;
	while (f && getline(&line, &cap, f) > 0) {
		char *c[7] = {0}, *s = line;
		line[strcspn(line, "\r\n")] = 0;
		for (size_t k = 0; k < LEN(c) && s; k++)
			c[k] = strsep(&s, "\t");
		if (!c[0] || !*c[0] || !c[1])
			continue;
		for (size_t k = 0; k < LEN(c); k++)
			if (c[k] && !*c[k])
				c[k] = NULL;
		push(&l, (Item){ Song, sdup(c[0]), sdup(S(c[1])), sdup(c[2]), sdup(c[3]), sdup(c[4]),
			sdup(c[5]), sdup(c[6]), NULL });
	}
	free(line);
	if (f)
		fclose(f);
	return l;
}

static char *datafile(const char *n) { return fmt("%s/%s", datadir, n); }
static int ishistory(const View *v) { return v && v->file && strstr(v->file, "/history.tsv"); }

/* ---- YouTube Music's own JSON API, as an anonymous visitor ---- */

typedef struct { char *p; size_t n; } Buf;

static size_t
bufwrite(char *p, size_t sz, size_t n, void *u)
{
	Buf *b = u;
	char *q;
	n *= sz;
	if (b->n + n > 64 << 20 || !(q = realloc(b->p, b->n + n + 1)))
		return 0;
	b->p = q;
	memcpy(b->p + b->n, p, n);
	b->p[b->n += n] = 0;
	return n;
}

static char *
quote(const char *s)
{
	char *r = ck(malloc(strlen(s) * 6 + 3)), *w = r;
	*w++ = '"';
	for (; *s; s++) {
		if (*s == '"' || *s == '\\') { *w++ = '\\'; *w++ = *s; }
		else if ((unsigned char)*s < ' ') w += sprintf(w, "\\u%04x", *s);
		else *w++ = *s;
	}
	*w++ = '"';
	*w = 0;
	return r;
}

/* POST {context, key: val, key: val...}; the list ends with NULL */
static J *
api(Block **mem, char **raw, char **err, const char *ep, int android, ...)
{
	Buf b = {0};
	char *url = fmt(API "%s?prettyPrint=false", ep), *body, *q;
	const char *k, *v;
	va_list ap;
	CURL *c = curl_easy_init();
	struct curl_slist *h = curl_slist_append(NULL, "Content-Type: application/json");
	long code = 0;
	CURLcode rc = CURLE_FAILED_INIT;
	J *j = NULL;

	*mem = NULL;
	body = fmt("{\"context\":{\"client\":{\"clientName\":\"%s\",\"clientVersion\":\"%s\","
		"\"hl\":\"en\"%s%s%s}}", android ? "ANDROID_MUSIC" : "WEB_REMIX",
		android ? "7.21.50" : "1.20261201.01.00",
		*country ? ",\"gl\":\"" : "", country, *country ? "\"" : "");
	va_start(ap, android);
	while ((k = va_arg(ap, const char *)))
		if ((v = va_arg(ap, const char *))) {
			q = quote(v);
			cat(&body, ",\""); cat(&body, k); cat(&body, "\":"); cat(&body, q);
			free(q);
		}
	va_end(ap);
	cat(&body, "}");
	for (int try = 0; c && try < 3; try++) {
		if (try)
			sleep(try);
		b.n = 0;
		curl_easy_setopt(c, CURLOPT_URL, url);
		curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
		curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
		curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, bufwrite);
		curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
		curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
		curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
		curl_easy_setopt(c, CURLOPT_TIMEOUT, 25L);
		rc = curl_easy_perform(c);
		curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
		if (rc == CURLE_OK && (code == 200 || (code >= 400 && code < 500 && code != 403 && code != 429)))
			break;
	}
	if (rc != CURLE_OK)
		*err = fmt("network: %s", curl_easy_strerror(rc));
	else if (code == 403 || code == 429)
		*err = sdup("YouTube is refusing requests from this network for now, try again in a bit");
	else if (code != 200)
		*err = fmt("YouTube answered HTTP %ld", code);
	else if (!b.p || !(j = jparse(b.p, mem)))
		*err = sdup("YouTube sent something unreadable");
	curl_easy_cleanup(c);
	curl_slist_free_all(h);
	free(url);
	free(body);
	*raw = b.p;
	return j;
}

/* ---- turning API pages into lists ---- */

typedef struct {
	Job *job;
	const char *card;        /* artist to assume inside a top result card */
	int playlist;
} Walk;

static char *
runs(J *text)
{
	char *s = NULL;
	for (J *r = jget(text, "runs.0"); r; r = r->next)
		if (jstr(r, "text"))
			cat(&s, jstr(r, "text"));
	return s;
}

static char *
dots(char *s)                            /* • to the quieter · */
{
	for (char *b; s && (b = strstr(s, "•")); ) {
		memcpy(b, "·", 2);
		memmove(b + 2, b + 3, strlen(b + 3) + 1);
	}
	return s;
}

static const char *
pagetype(J *run)
{
	return S(jstr(run, "navigationEndpoint.browseEndpoint.browseEndpointContextSupportedConfigs"
		".browseEndpointContextMusicConfig.pageType"));
}

static int
istime(const char *s)
{
	return isdigit((unsigned char)*s) && strchr(s, ':') && !s[strspn(s, "0123456789:")];
}

static int
ends(const char *s, const char *e)
{
	size_t a = strlen(s), b = strlen(e);
	return a >= b && !strcmp(s + a - b, e);
}

/* "Song • Artist & Other • Album • 3:21": sort the pieces into fields */
static void
fields(Item *it, J *text)
{
	char *seg = NULL;
	const char *type = "", *id = NULL;
	for (J *r = jget(text, "runs.0"); ; r = r->next) {
		const char *t = r ? S(jstr(r, "text")) : NULL;
		if (t && strcmp(t, " • ")) {
			cat(&seg, t);
			if (*pagetype(r) && !id) {
				type = pagetype(r);
				id = jstr(r, "navigationEndpoint.browseEndpoint.browseId");
			}
			continue;
		}
		if (seg && *seg) {
			if (strstr(type, "ALBUM")) {
				if (!it->album) { it->album = sdup(seg); it->bid = sdup(id); }
			} else if (istime(seg)) {
				if (!it->dur) it->dur = sdup(seg);
			} else if (!it->artist && (id || (!ends(seg, " plays") && !ends(seg, " views")
			    && strcmp(seg, "Song") && strcmp(seg, "Video") && strcmp(seg, "Episode")))) {
				it->artist = sdup(seg);
				it->aid = sdup(id);
			}
		}
		set(&seg, NULL);
		type = "", id = NULL;
		if (!r)
			break;
	}
}

static void
additem(Walk *w, Item i)
{
	if (i.id && i.title && *i.title)
		push(&w->job->l, i);
	else
		itemfree(&i);
}

/* fill in where an item leads; 0 if nowhere */
static int
target(Item *i, J *ep)
{
	const char *s;
	if ((s = jstr(ep, "watchEndpoint.videoId"))) {
		i->kind = Song;
		i->id = sdup(s);
	} else if ((s = jstr(ep, "browseEndpoint.browseId"))) {
		i->kind = Page;
		i->id = sdup(s);
		i->par = sdup(jstr(ep, "browseEndpoint.params"));
	} else if ((s = jstr(ep, "watchPlaylistEndpoint.playlistId"))) {
		i->kind = Page;
		i->id = fmt("VL%s", s);
	}
	return i->id != NULL;
}

static void
addrow(Walk *w, J *r)
{
	Item i = { .kind = Song };
	J *c = jget(r, "flexColumns.0"), *t;
	const char *s;

	t = jget(c, "musicResponsiveListItemFlexColumnRenderer.text");
	i.title = runs(t);
	if ((s = jstr(r, "playlistItemData.videoId")))
		i.id = sdup(s);
	else if (!target(&i, jget(r, "navigationEndpoint")))
		target(&i, jget(t, "runs.0.navigationEndpoint"));
	for (c = c ? c->next : NULL; c; c = c->next) {
		t = jget(c, "musicResponsiveListItemFlexColumnRenderer.text");
		if (i.kind == Song)
			fields(&i, t);
		else {
			char *sub = dots(runs(t));
			if (sub && !i.artist)
				i.artist = sub;
			else
				free(sub);
		}
	}
	if (!i.dur)
		i.dur = runs(jget(r, "fixedColumns.0.musicResponsiveListItemFixedColumnRenderer.text"));
	if (i.kind == Song && !i.artist && w->card)
		i.artist = sdup(w->card);
	additem(w, i);
}

static void
addcard(Walk *w, J *r)
{
	Item i = {0};
	i.title = runs(jget(r, "title"));
	if (!target(&i, jget(r, "navigationEndpoint")) && !target(&i, jget(r, "onTap")))
		target(&i, jget(r, "title.runs.0.navigationEndpoint"));
	if (i.kind == Song)
		fields(&i, jget(r, "subtitle"));
	else
		i.artist = dots(runs(jget(r, "subtitle")));
	additem(w, i);
}

static void
addpanel(Walk *w, J *r)
{
	Item i = { .kind = Song, .id = sdup(jstr(r, "videoId")), .title = runs(jget(r, "title")),
		.dur = runs(jget(r, "lengthText")) };
	fields(&i, jget(r, "longBylineText"));
	additem(w, i);
}

static void
addhead(Walk *w, char *title)
{
	List *l = &w->job->l;
	while (l->n && l->v[l->n - 1].kind == Head)
		removeat(l, l->n - 1);
	if (!title)
		return;
	if (l->n)
		push(l, (Item){ .kind = Head });
	push(l, (Item){ .kind = Head, .title = title });
}

static void
walk(Walk *w, J *o)
{
	static const char *skip[] = { "menu", "overlay", "thumbnail", "thumbnailOverlay",
		"responseContext", "trackingParams", "playerOverlays", "videoReporting", "background",
		"subscriptionButton", "frameworkUpdates", "microformat" };
	static const char *shelves[] = { "musicShelfRenderer", "musicPlaylistShelfRenderer",
		"musicCarouselShelfRenderer", "gridRenderer", "musicCardShelfRenderer" };
	static const char *headers[] = { "musicResponsiveHeaderRenderer", "musicImmersiveHeaderRenderer",
		"musicVisualHeaderRenderer", "musicHeaderRenderer", "musicDetailHeaderRenderer" };
	Job *job = w->job;

	for (J *k = o ? o->kid : NULL; k; k = k->next) {
		size_t i;
		if (k->t != 'o' && k->t != 'a')
			continue;
		if (!k->k) {
			walk(w, k);
			continue;
		}
		for (i = 0; i < LEN(skip) && strcmp(k->k, skip[i]); i++);
		if (i < LEN(skip))
			continue;
		if (!strcmp(k->k, "musicResponsiveListItemRenderer"))
			addrow(w, k);
		else if (!strcmp(k->k, "musicTwoRowItemRenderer") ||
		    !strcmp(k->k, "musicMultiRowListItemRenderer"))
			addcard(w, k);
		else if (!strcmp(k->k, "playlistPanelVideoRenderer"))
			addpanel(w, k);
		else if (!strcmp(k->k, "musicNavigationButtonRenderer")) {
			Item it = { .title = runs(jget(k, "buttonText")) };
			target(&it, jget(k, "clickCommand"));
			additem(w, it);
		} else if (!strcmp(k->k, "continuations")) {
			const char *c = jstr(k, "0.nextContinuationData.continuation");
			if (c && !w->playlist)
				set(&job->cont, sdup(c));
		} else if (!strcmp(k->k, "continuationItemRenderer")) {
			const char *c = jstr(k, "continuationEndpoint.continuationCommand.token");
			if (c)
				set(&job->cont, sdup(c));
		} else {
			for (i = 0; i < LEN(headers) && strcmp(k->k, headers[i]); i++);
			if (i < LEN(headers)) {
				char *t = runs(jget(k, "title")), *s = runs(jget(k, "secondSubtitle"));
				if (!s)
					s = runs(jget(k, "monthlyListenerCount"));
				char *by = runs(jget(k, "straplineTextOne"));
				const char *aid = jstr(k, "straplineTextOne.runs.0.navigationEndpoint.browseEndpoint.browseId");
				char *ty = runs(jget(k, "subtitle"));
				for (int n = 0; by && n < job->l.n; n++) {
					Item *it = &job->l.v[n];
					if (it->kind != Song)
						break;
					if (!it->artist) { it->artist = sdup(by); it->aid = sdup(aid); }
					if (!it->album && starts(job->a, "MPREb")) {
						it->album = sdup(t);
						it->bid = sdup(job->a);
					}
				}
				if (t)
					set(&job->title, t);
				char *sub = NULL, *p[] = { by, ty, s };
				for (int n = 0; n < 3; n++)
					if (p[n] && *p[n]) {
						if (sub) cat(&sub, " · ");
						cat(&sub, p[n]);
					}
				if (sub)
					set(&job->sub, dots(sub));
				free(by); free(ty); free(s);
				continue;
			}
			for (i = 0; i < LEN(shelves) && strcmp(k->k, shelves[i]); i++);
			if (i == LEN(shelves)) {
				walk(w, k);
				continue;
			}
			J *more = jget(k, "bottomEndpoint"), *h = jget(k, "header");
			char *t = runs(jget(k, "title")), *card = NULL;
			J *c = jget(k, "contents");
			if (!c)
				c = jget(k, "items");
			if (h && h->kid) {
				if (!t)
					t = runs(jget(h->kid, "title"));
				if (!more)
					more = jget(h->kid, "moreContentButton.buttonRenderer.navigationEndpoint");
			}
			if (i == 4) {
				addhead(w, sdup("Top result"));
				addcard(w, k);
				card = t;
				t = NULL;
			} else if (t && *t)
				addhead(w, t);
			else
				set(&t, NULL);
			int n = job->l.n;
			w->card = card;
			walk(w, c);
			w->card = NULL;
			J *cn = jget(k, "continuations.0.nextContinuationData.continuation");
			if (cn && cn->s)
				set(&job->cont, sdup(cn->s));
			if (t && more && job->l.n > n) {
				Item it = { .title = fmt("All %s", t) };
				it.title[4] = tolower((unsigned char)it.title[4]);
				target(&it, more);
				additem(w, it);
			}
			free(card);
		}
	}
}

/* ---- jobs: each runs in its own thread and reports through the wake pipe ---- */

static const struct { const char *name, *par; } filters[] = {
	{ "all", NULL },
	{ "songs",     "EgWKAQIIAWoMEA4QChADEAQQCRAF" },
	{ "albums",    "EgWKAQIYAWoMEA4QChADEAQQCRAF" },
	{ "artists",   "EgWKAQIgAWoMEA4QChADEAQQCRAF" },
	{ "playlists", "EgWKAQIoAWoMEA4QChADEAQQCRAF" },
	{ "videos",    "EgWKAQIQAWoMEA4QChADEAQQCRAF" },
};

/* run argv, return stderr when errs is 1, both outputs when 2, else stdout */
static char *
capture(char *const argv[], int errs, int *status)
{
	extern char **environ;
	posix_spawn_file_actions_t fa;
	int p[2];
	pid_t pid;
	Buf b = {0};
	char tmp[4096];
	ssize_t n;

	*status = -1;
	if (pipe(p))
		return NULL;
	fcntl(p[0], F_SETFD, FD_CLOEXEC);
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&fa, p[1], errs ? 2 : 1);
	if (errs == 2)
		posix_spawn_file_actions_adddup2(&fa, p[1], 1);
	else
		posix_spawn_file_actions_addopen(&fa, errs ? 1 : 2, "/dev/null", O_WRONLY, 0);
	n = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&fa);
	close(p[1]);
	if (n) {
		close(p[0]);
		*status = 127;
		return NULL;
	}
	while ((n = read(p[0], tmp, sizeof tmp)) > 0 || (n < 0 && errno == EINTR))
		if (n > 0)
			bufwrite(tmp, 1, n, &b);
	close(p[0]);
	while (waitpid(pid, status, 0) < 0 && errno == EINTR);
	*status = WIFEXITED(*status) ? WEXITSTATUS(*status) : 1;
	return b.p;
}

static void
addline(Job *j, long ms, const char *s, size_t n)
{
	j->ly = ck(realloc(j->ly, (j->nly + 1) * sizeof *j->ly));
	j->ly[j->nly++] = (Line){ ms, ck(strndup(s, n)) };
}

static void
lyricsjob(Job *job)
{
	Block *m;
	char *raw, *id = NULL;
	J *j = api(&m, &raw, &job->err, "next", 0, "videoId", job->a, NULL);
	for (J *t = jget(j, "contents.singleColumnMusicWatchNextResultsRenderer.tabbedRenderer"
	    ".watchNextTabbedResultsRenderer.tabs.0"); t; t = t->next) {
		const char *b = jstr(t, "tabRenderer.endpoint.browseEndpoint.browseId");
		if (starts(b, "MPLY"))
			id = sdup(b);
	}
	jfree(m);
	free(raw);
	if (!id)
		return;
	j = api(&m, &raw, &job->err, "browse", 1, "browseId", id, NULL);
	for (J *l = jget(j, "contents.elementRenderer.newElement.type.componentType.model"
	    ".timedLyricsModel.lyricsData.timedLyricsData.0"); l; l = l->next) {
		const char *ms = jstr(l, "cueRange.startTimeMilliseconds"), *s = S(jstr(l, "lyricLine"));
		addline(job, ms ? atol(ms) : -1, s, strlen(s));
	}
	jfree(m);
	free(raw);
	if (!job->nly) {
		set(&job->err, NULL);
		j = api(&m, &raw, &job->err, "browse", 0, "browseId", id, NULL);
		const char *s = jstr(j, "contents.sectionListRenderer.contents.0"
			".musicDescriptionShelfRenderer.description.runs.0.text");
		while (s && *s) {
			size_t n = strcspn(s, "\r\n");
			addline(job, -1, s, n);
			s += n;
			if (*s == '\r') s++;
			if (*s == '\n') s++;
		}
		jfree(m);
		free(raw);
	}
	free(id);
}

static void
lookup(Job *job, int quick)
{
	int st;
	char *url = fmt(WATCH "%s", job->a), *s;
	char *argv[] = { (char *)ytdlp, "--no-warnings", "--no-playlist", "-f", (char *)format,
		"--print", "%(http_headers.User-Agent)s\t%(url)s", url,
		quick ? "--extractor-args" : NULL, QUICK, NULL };
	s = capture(argv, 2, &st);
	for (char *p = s, *l, *t; (l = strsep(&p, "\r\n")); )
		if (!st && !job->out && (t = strstr(l, "\thttp"))) {
			*t = 0;
			job->out = sdup(t + 1);
			job->title = sdup(l);
		} else if (strstr(l, "not a bot"))
			set(&job->err, sdup(l));
	free(s);
	free(url);
}

/* job->b: "quick" or "full" for just that lookup, NULL to let the full one,
 * which can use a token plugin, answer a bot check. Tells which one worked. */
static void
resolvejob(Job *job)
{
	int full = eq(job->b, "full");
	if (!full)
		lookup(job, 1);
	if (full || (!job->b && job->err)) {
		set(&job->err, NULL);
		lookup(job, 0);
		set(&job->b, sdup("full"));
	}
}

static void
downloadjob(Job *job)
{
	int st;
	char *dir = expand(musicdir), *url = fmt(WATCH "%s", job->a), *s;
	char *tpl = fmt("%s/%%(title)s [%%(id)s].%%(ext)s", dir);
	char *argv[] = { (char *)ytdlp, "--no-warnings", "--no-playlist", "-q", "-x", "-f",
		(char *)format, "--embed-metadata", "--embed-thumbnail", "-o", tpl, url, NULL };
	mkdirs(dir);
	s = capture(argv, 1, &st);
	if (st == 127)
		job->err = fmt("can't run %s", ytdlp);
	else if (st) {
		char *l = s ? s : "";
		for (char *n; (n = strchr(l, '\n')) && n[1]; l = n + 1);
		job->err = fmt("%.200s", *l ? l : "download failed");
		job->err[strcspn(job->err, "\n")] = 0;
	} else
		job->out = fmt("saved %s to %s", job->b, musicdir);
	free(s); free(dir); free(url); free(tpl);
}

static void *
worker(void *arg)
{
	Job *job = arg;
	Block *m = NULL;
	char *raw = NULL;
	J *j = NULL;
	Walk w = { job, NULL, starts(job->a, "VL") };

	switch (job->type) {
	case JPage:
		if (starts(job->a, "search:"))
			j = api(&m, &raw, &job->err, "search", 0, "query", job->a + 7, "params", job->b, NULL);
		else
			j = api(&m, &raw, &job->err, "browse", 0, "browseId", job->a, "params", job->b, NULL);
		break;
	case JCont:
		j = api(&m, &raw, &job->err, starts(job->a, "search:") ? "search" : "browse", 0,
			"continuation", job->b, NULL);
		break;
	case JRadio: {
		char *pl = fmt("RDAMVM%s", job->a);
		j = api(&m, &raw, &job->err, "next", 0, "videoId", job->a, "playlistId", pl, NULL);
		free(pl);
		break;
	}
	case JOpen:
		j = api(&m, &raw, &job->err, "next", 0, "videoId", job->a, NULL);
		break;
	case JSuggest:
		j = api(&m, &raw, &job->err, "music/get_search_suggestions", 0, "input", job->a, NULL);
		for (J *c = jget(j, "contents.0.searchSuggestionsSectionRenderer.contents.0"); c; c = c->next) {
			char *t = runs(jget(c, "searchSuggestionRenderer.suggestion"));
			if (t)
				push(&job->l, (Item){ .kind = Info, .title = t });
		}
		j = NULL;
		break;
	case JLyrics:   lyricsjob(job); break;
	case JResolve:  resolvejob(job); break;
	case JDownload: downloadjob(job); break;
	}
	if (j) {
		walk(&w, j);
		addhead(&w, NULL);
	}
	jfree(m);
	free(raw);
	/* pointers are far below PIPE_BUF, so this write is atomic */
	while (write(wake[1], &job, sizeof job) < 0 && errno == EINTR);
	return NULL;
}

static void
start(int type, int view, int then, const char *a, const char *b)
{
	Job *j = ck(calloc(1, sizeof *j));
	pthread_t t;
	pthread_attr_t at;
	*j = (Job){ .type = type, .view = view, .then = then, .a = sdup(a), .b = sdup(b) };
	pthread_attr_init(&at);
	pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
	if (pthread_create(&t, &at, worker, j))
		die("can't start a thread");
	pthread_attr_destroy(&at);
}

/* ---- views ---- */

static void
viewfree(View *v)
{
	listfree(&v->l);
	free(v->title); free(v->sub); free(v->browse); free(v->par);
	free(v->query); free(v->file); free(v->cont); free(v->err);
	free(v);
}

static View *
pushview(int t, char *title)
{
	View *v = ck(calloc(1, sizeof *v));
	if (depth[t] == LEN(tabs[t])) {
		viewfree(tabs[t][1]);
		memmove(&tabs[t][1], &tabs[t][2], (LEN(tabs[t]) - 2) * sizeof(View *));
		depth[t]--;
	}
	v->id = vid++;
	v->title = title;
	tabs[t][depth[t]++] = v;
	visual = -1;
	return v;
}

static void
fixsel(View *v)
{
	int n = v->l.n, d;
	v->sel = CLAMP(v->sel, 0, MAX(n - 1, 0));
	for (d = v->sel; d < n && v->l.v[d].kind == Head; d++);
	if (d == n)
		for (d = v->sel; d > 0 && v->l.v[d].kind == Head; d--);
	v->sel = MIN(d, MAX(n - 1, 0));
}

static void
loadpage(View *v)
{
	v->loading = 1;
	set(&v->err, NULL);
	start(JPage, v->id, ThenShow, v->browse, v->par);
}

static void
openpage(int t, const Item *i)
{
	View *v = pushview(t, sdup(i->title));
	v->browse = sdup(i->id);
	v->par = sdup(i->par);
	v->whole = starts(i->id, "VL") || starts(i->id, "MPREb") || starts(i->id, "MPSP");
	tab = t;
	loadpage(v);
}

static void
addlink(List *l, int kind, const char *title, const char *sub, char *id)
{
	push(l, (Item){ .kind = kind, .title = sdup(title), .artist = sdup(sub), .id = id });
}

static void
explore(List *l)
{
	push(l, (Item){ .kind = Head, .title = sdup("Explore") });
	addlink(l, Page, "Charts", "what is big right now", sdup("FEmusic_charts"));
	addlink(l, Page, "New releases", "albums, singles and videos", sdup("FEmusic_new_releases"));
	addlink(l, Page, "Moods and genres", "playlists for a time and place", sdup("FEmusic_moods_and_genres"));
}

static void
loadfile(View *v)
{
	listfree(&v->l);
	v->l = loadlist(v->file);
	if (ishistory(v)) {
		List r = {0};
		for (int i = v->l.n - 1; i >= 0 && r.n < histmax; i--)
			push(&r, itemdup(&v->l.v[i]));
		listfree(&v->l);
		v->l = r;
	}
	fixsel(v);
}

static void
loadlibrary(void)
{
	View *v = tabs[Library][0];
	glob_t g;
	char *pat = datafile("playlists/*.tsv");
	listfree(&v->l);
	push(&v->l, (Item){ .kind = Head, .title = sdup("Yours") });
	addlink(&v->l, File, "Favourites", "songs you marked with f", datafile("favourites.tsv"));
	addlink(&v->l, File, "History", "newest first", datafile("history.tsv"));
	if (!glob(pat, 0, NULL, &g)) {
		push(&v->l, (Item){ .kind = Head });
		push(&v->l, (Item){ .kind = Head, .title = sdup("Playlists") });
		for (size_t i = 0; i < g.gl_pathc; i++) {
			char *n = sdup(strrchr(g.gl_pathv[i], '/') + 1);
			n[strlen(n) - 4] = 0;
			List l = loadlist(g.gl_pathv[i]);
			char *s = fmt("%d song%s", l.n, l.n == 1 ? "" : "s");
			addlink(&v->l, File, n, s, sdup(g.gl_pathv[i]));
			listfree(&l);
			free(n);
			free(s);
		}
		globfree(&g);
	}
	free(pat);
	fixsel(v);
}

/* a file changed: reload whatever shows it */
static void
filechanged(const char *path)
{
	loadlibrary();
	for (int t = 0; t < NTab; t++)
		for (int i = 0; i < depth[t]; i++)
			if (eq(tabs[t][i]->file, path))
				loadfile(tabs[t][i]);
}

static void
more(View *v)
{
	if (!v || !v->cont || v->loading || MAX(v->sel, v->top + H - 9) < v->l.n - 15)
		return;
	v->loading = 1;
	start(JCont, v->id, ThenShow, v->browse, v->cont);
	set(&v->cont, NULL);
}

static void
search(const char *q)
{
	View *v;
	if (!*q)
		return;
	while (depth[Search])
		viewfree(tabs[Search][--depth[Search]]);
	v = pushview(Search, sdup(q));
	v->query = sdup(q);
	v->browse = fmt("search:%s", q);
	v->par = sdup(filters[filter].par);
	tab = Search;
	loadpage(v);
}

/* ---- queue ---- */

static void
snapshot(void)
{
	listfree(&undo);
	undo = listdup(&Q);
	undocur = cur;
	undoset = 1;
}

static void
qinsert(int at, Item i)
{
	insert(&Q, at, i);
	if (cur >= at)
		cur++;
}

static void
qremove(int at)
{
	removeat(&Q, at);
	if (at == cur)
		gone = 1;
	if (at <= cur)
		cur--;
}

static int
addsongs(const List *l, int at)
{
	int n = 0;
	for (int i = 0; i < l->n; i++)
		if (l->v[i].kind == Song)
			qinsert(at + n++, itemdup(&l->v[i]));
	return n;
}

static void
radio(int thenplay)
{
	if (radioing || !hasnow)
		return;
	const char *seed = Q.n ? Q.v[Q.n - 1].id : now.id;
	radioing = 1;
	wantnext = thenplay;
	start(JRadio, 0, 0, seed, NULL);
}

static long
ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}

/* Each lookup costs YouTube half a dozen requests, and it blocks people who
 * make many, so remember them. Links work for about six hours. */
static int
link_(const char *id)
{
	for (size_t i = 0; i < LEN(links); i++)
		if (eq(links[i].id, id) && time(NULL) - links[i].at < 5 * 3600)
			return i;
	return -1;
}

static void
addlookup(const char *id, const char *url, const char *ua)
{
	static size_t next;
	int i = link_(id);
	if (i < 0)
		i = next++ % LEN(links);
	set(&links[i].id, sdup(id));
	set(&links[i].url, sdup(url));
	set(&links[i].ua, sdup(ua));
	links[i].at = time(NULL);
}

static char *localfile(const char *);
static int seconds(const char *);

static void
resolve(const char *id)
{
	time_t t = time(NULL);
	start(JResolve, 0, 0, id, t - botat < 300 ? "quick" : t - fullat < 3600 ? "full" : NULL);
}

/* look up the next song shortly before it is due, so skipping costs nothing */
static void
prefetch(void)
{
	int n = cur + 1;
	/* newer mpv's first guess at the length can be far too short */
	double len = MAX(dur, seconds(now.dur));
	char *f;
	if (!loaded || paused || ms() - playedat < 3000 || len <= 0 || len - pos > 30 || n >= Q.n || repeat == RepOne ||
	    eq(preid, Q.v[n].id) || time(NULL) - botat < 300)
		return;
	set(&preid, sdup(Q.v[n].id));
	prebusy = 0;
	if ((f = localfile(preid)) || link_(preid) >= 0) {
		free(f);
		return;
	}
	prebusy = 1;
	resolve(preid);
}

/* the queue or the playing track changed: get ready for what follows */
static void
lookahead(void)
{
	if (!loaded)
		return;
	if (autoplay && !repeat && cur >= Q.n - 2)
		radio(wantnext);
	prefetch();
}

static char *
localfile(const char *id)
{
	char *dir = expand(musicdir), *pat = fmt("%s/*\\[%s\\].*", dir, id), *r = NULL;
	glob_t g;
	if (!glob(pat, 0, NULL, &g)) {
		if (!ends(g.gl_pathv[0], ".part"))
			r = sdup(g.gl_pathv[0]);
		globfree(&g);
	}
	free(dir);
	free(pat);
	if (!r && CACHEMB > 0 && id) {
		r = fmt("%s/%s.mka", cachedir, id);
		if (access(r, R_OK))
			set(&r, NULL);
	}
	return r;
}

/* Songs heard before play from disk: no lookup, no download. Once mpv holds
 * all of one in memory, have it write that out. */
static void
keep(void)
{
	static long last;
	mpv_node st;
	int whole = 0;
	if (CACHEMB <= 0 || !loaded || keeping || eq(keepid, now.id) || strchr(now.id, '/') || ms() - last < 1000)
		return;
	last = ms();
	char *f = localfile(now.id);
	if (f) {
		utimes(f, NULL);         /* the cache drops what was heard longest ago */
		free(f);
		set(&keepid, sdup(now.id));
		return;
	}
	if (mpv_get_property(mpv, "demuxer-cache-state", MPV_FORMAT_NODE, &st) < 0)
		return;
	if (st.format == MPV_FORMAT_NODE_MAP)
		for (int i = 0; i < st.u.list->num; i++) {
			const char *k = st.u.list->keys[i];
			if (!strcmp(k, "bof-cached") || !strcmp(k, "eof-cached"))
				whole += st.u.list->values[i].u.flag;
		}
	mpv_free_node_contents(&st);
	if (whole != 2)
		return;
	set(&keepid, sdup(now.id));
	f = fmt("%s/tmp.mka", cachedir);
	const char *cmd[] = { "dump-cache", "0", "1e6", f, NULL };
	keeping = mpv_command_async(mpv, KEEP, cmd) >= 0;
	free(f);
}

static void
kept(int err)                            /* mpv is done writing: file it, make room */
{
	char *tmp = fmt("%s/tmp.mka", cachedir), *f = fmt("%s/%s.mka", cachedir, keepid);
	keeping = 0;
	if (err < 0 || !eq(keepid, now.id) || rename(tmp, f))    /* skipped meanwhile: may be cut short */
		unlink(tmp);
	free(tmp);
	free(f);
	for (;;) {
		char *old = NULL, *pat = fmt("%s/*.mka", cachedir);
		double sum = 0;
		time_t t = 0;
		struct stat sb;
		glob_t g;
		if (!glob(pat, 0, NULL, &g)) {
			for (size_t i = 0; i < g.gl_pathc; i++)
				if (!stat(g.gl_pathv[i], &sb)) {
					sum += sb.st_size;
					if (!old || sb.st_mtime < t) {
						t = sb.st_mtime;
						set(&old, sdup(g.gl_pathv[i]));
					}
				}
			globfree(&g);
		}
		free(pat);
		int done = !old || sum <= CACHEMB * 1048576.0 || unlink(old);
		free(old);
		if (done)
			break;
	}
}

static void
status(void)
{
	static char last[1024];
	char s[1024] = "";
	char *p;
	FILE *f;
	if (hasnow)
		snprintf(s, sizeof s, "%s %s%s%s\n", paused ? "‖" : !loaded ? "…" : "▶", now.title,
			now.artist ? " - " : "", S(now.artist));
	if (!strcmp(s, last))
		return;
	strcpy(last, s);
	p = fmt("%s/now", rundir);
	if ((f = fopen(p, "w"))) {
		fputs(s, f);
		fclose(f);
	}
	free(p);
}

static void
load(int force)
{
	char *file = localfile(now.id), *url;
	int l = force ? -1 : link_(now.id);
	char st[32];

	*mpverr = 0;
	loaded = 0;
	loadat = 0;
	usedpre = !file && l >= 0;
	if (!file && l < 0) {
		if (!force && ms() - lastlook < 1000 && !eq(lookid, now.id)) {    /* skipping along: wait for the song that stays */
			const char *halt[] = { "stop", NULL };
			mpv_command_async(mpv, 0, halt);
			loadat = ms() + 700;
			return;
		}
		lastlook = ms();
		if (!force) {
			const char *halt[] = { "stop", NULL };
			mpv_command_async(mpv, 0, halt);
			if (!eq(lookid, now.id)) {
				set(&lookid, sdup(now.id));
				if (!eq(preid, now.id) || !prebusy)
					resolve(now.id);
			}
			return;
		}
	}
	set(&lookid, NULL);
	url = file ? sdup(file) : usedpre ? sdup(links[l].url) : fmt("ytdl://" WATCH "%s", now.id);
	const char *cmd[] = { "loadfile", url, "replace", NULL };
	snprintf(st, sizeof st, "%.2f", startpos);
	mpv_set_property_string(mpv, "start", startpos > 0 ? st : "none");
	mpv_set_property_string(mpv, "user-agent", usedpre && links[l].ua ? links[l].ua : "libmpv");
	mpv_set_property_string(mpv, "force-media-title", now.title);
	mpv_set_property_string(mpv, "pause", paused ? "yes" : "no");
	askedpos = startpos;
	mpv_command_async(mpv, 0, cmd);
	free(url);
	free(file);
}

static void
setnow(int i)
{
	cur = i;
	gone = 0;
	itemfree(&now);
	now = itemdup(&Q.v[i]);
	hasnow = 1;
	pos = dur = 0;
	lyoff = 0;
}

static void
play(int i, double at)
{
	if (i < 0 || i >= Q.n)
		return;
	setnow(i);
	startpos = at;
	paused = 0;
	load(0);
	needlyrics();
}

static void
stop(void)
{
	const char *cmd[] = { "stop", NULL };
	mpv_command_async(mpv, 0, cmd);
	hasnow = loaded = loadat = 0;
	set(&lookid, NULL);
	cur = -1;
	itemfree(&now);
}

static void
advance(int ended)
{
	if (ended && repeat == RepOne && !gone && cur >= 0)
		play(cur, 0);
	else if (cur + 1 < Q.n)
		play(cur + 1, 0);
	else if (repeat == RepAll && Q.n)
		play(0, 0);
	else if (autoplay && hasnow) {
		wantnext = 1;
		radio(1);
		say(0, "finding something similar");
	} else if (ended) {
		stop();
		say(0, "end of queue");
	} else
		say(0, "nothing after this one");
}

static void
remember(void)                           /* append to history */
{
	static char last[64];
	char *p;
	FILE *f;
	if (!strcmp(last, now.id))
		return;
	snprintf(last, sizeof last, "%s", now.id);
	p = datafile("history.tsv");
	if ((f = fopen(p, "a"))) {
		putsong(f, &now);
		fclose(f);
		filechanged(p);
	}
	free(p);
	if (notify[0]) {
		extern char **environ;
		const char *argv[16];
		size_t n = 0;
		pid_t pid;
		for (; n < LEN(notify) && notify[n] && n < 11; n++)
			argv[n] = notify[n];
		argv[n++] = now.title;
		argv[n++] = S(now.artist);
		argv[n++] = S(now.album);
		argv[n] = NULL;
		if (!posix_spawnp(&pid, argv[0], NULL, NULL, (char **)argv, environ))
			waitpid(pid, NULL, 0);
	}
}

static void
needlyrics(void)
{
	if (!hasnow || (tab != Lyrics && side != SideLyrics) || eq(lyid, now.id) || lybusy)
		return;
	while (nly)
		free(ly[--nly].s);
	set(&lyid, sdup(now.id));
	set(&lyerr, NULL);
	lybusy = 1;
	start(JLyrics, 0, 0, lyid, NULL);
}

static void
botcheck(void)
{
	/* YouTube distrusts this network: more requests make that worse */
	botat = time(NULL);
	loaded = fails = 0;
	paused = 1;
	say(1, "YouTube wants a bot check from your network. Try later, or see the README");
}

/* ---- results ---- */

static void
finish(Job *j)
{
	View *v = j->view ? findview(j->view) : NULL;
	switch (j->type) {
	case JPage:
	case JCont:
		if (j->then != ThenShow) {
			if (j->err) {
				say(1, "%s", j->err);
				break;
			}
			snapshot();
			int n = addsongs(&j->l, j->then == ThenAppend ? Q.n : cur + 1);
			say(0, n ? "%d songs queued" : "no songs in there", n);
			if (!hasnow && n)
				play(Q.n - n, 0);
			else
				lookahead();
			break;
		}
		if (!v || (j->type == JPage && (!eq(v->browse, j->a)
		    || strcmp(S(v->par), S(j->b)))))
			break;
		v->loading = 0;
		if (j->err) {
			if (v->l.n)
				say(1, "%s", j->err);
			else
				set(&v->err, sdup(j->err));
			break;
		}
		if (j->title && !v->query && strcmp(j->a, "FEmusic_home"))
			set(&v->title, sdup(j->title));
		if (j->sub)
			set(&v->sub, sdup(j->sub));
		set(&v->cont, sdup(j->cont));
		if (j->l.n && v->l.n && j->l.v[0].kind == Head)
			push(&v->l, (Item){ .kind = Head });
		for (int i = 0; i < j->l.n; i++)
			push(&v->l, itemdup(&j->l.v[i]));
		if (!v->l.n)
			set(&v->err, sdup("Nothing here."));
		fixsel(v);
		break;
	case JOpen:
		if (j->l.n) {
			snapshot();
			qinsert(cur + 1, itemdup(&j->l.v[0]));
			play(cur + 1, 0);
		} else
			say(1, "%s", j->err ? j->err : "no such video");
		break;
	case JRadio: {
		int n = 0, at = Q.n;
		radioing = 0;
		if (j->l.n && Q.n && !Q.v[Q.n - 1].dur && eq(Q.v[Q.n - 1].id, j->l.v[0].id))
			Q.v[Q.n - 1].dur = sdup(j->l.v[0].dur);
		for (int i = 0; i < j->l.n; i++)
			if (j->l.v[i].kind == Song && indexof(&Q, j->l.v[i].id) < 0) {
				push(&Q, itemdup(&j->l.v[i]));
				n++;
			}
		if (!n)
			say(1, "no radio: %s", j->err ? j->err : "nothing similar found");
		if (wantnext) {
			wantnext = 0;
			if (n)
				play(at, 0);
		} else
			prefetch();
		break;
	}
	case JSuggest:
		sugbusy = 0;
		if (prompting == ':' && starts(input, "search ")) {
			listfree(&sug);
			sug = j->l;
			memset(&j->l, 0, sizeof j->l);
			sugsel = -1;
		}
		break;
	case JLyrics:
		lybusy = 0;
		if (!hasnow || !eq(j->a, now.id)) {
			set(&lyid, NULL);
			needlyrics();
			break;
		}
		ly = (free(ly), j->ly);
		nly = j->nly;
		j->ly = NULL;
		j->nly = 0;
		lytimed = nly && ly[nly - 1].ms >= 0;
		set(&lyerr, sdup(j->err ? j->err : nly ? NULL : "No lyrics for this one."));
		if (j->err)
			set(&lyid, NULL);    /* allow another try */
		break;
	case JResolve:
		if (j->out)
			addlookup(j->a, j->out, j->title);
		if (eq(j->a, preid))
			prebusy = 0;
		if (j->err)
			botat = time(NULL);
		else if (j->out && eq(j->b, "full"))
			fullat = time(NULL);
		if (j->out)
			botat = 0;
		if (!eq(j->a, lookid))
			break;
		set(&lookid, NULL);
		if (!hasnow || !eq(j->a, now.id))
			break;
		if (j->err)
			botcheck();
		else
			load(!j->out);
		break;
	case JDownload:
		say(!!j->err, "%s", j->err ? j->err : j->out);
		break;
	}
	listfree(&j->l);
	while (j->nly)
		free(j->ly[--j->nly].s);
	free(j->ly);
	free(j->a); free(j->b); free(j->title); free(j->sub);
	free(j->cont); free(j->err); free(j->out);
	free(j);
}

/* ---- mpv ---- */

static void
mpvwake(void *u)
{
	Job *none = NULL;
	(void)!write(wake[1], &none, sizeof none);
}

static void
mpvevents(void)
{
	mpv_event *e;
	while ((e = mpv_wait_event(mpv, 0))->event_id != MPV_EVENT_NONE) {
		if (e->event_id == MPV_EVENT_PROPERTY_CHANGE) {
			mpv_event_property *p = e->data;
			int flag = p->format == MPV_FORMAT_FLAG && *(int *)p->data;
			double d = p->format == MPV_FORMAT_DOUBLE ? *(double *)p->data : 0;
			if (!strcmp(p->name, "time-pos")) { if (loaded) pos = d; keep(); }
			else if (!strcmp(p->name, "duration")) dur = d;
			else if (!strcmp(p->name, "paused-for-cache")) buffering = flag;
		} else if (e->event_id == MPV_EVENT_COMMAND_REPLY) {
			if (e->reply_userdata == KEEP)
				kept(e->error);
		} else if (e->event_id == MPV_EVENT_LOG_MESSAGE) {
			mpv_event_log_message *m = e->data;
			if (!*mpverr) {
				const char *s = starts(m->text, "ERROR: ") ? m->text + 7 : m->text;
				snprintf(mpverr, sizeof mpverr, "%s", s);
				mpverr[strcspn(mpverr, "\n")] = 0;
			}
		} else if (e->event_id == MPV_EVENT_FILE_LOADED) {
			if (!hasnow)
				continue;
			loaded = 1;
			playedat = ms();
			fails = 0;
			if (startpos != askedpos) {      /* sought while loading */
				char s[32];
				snprintf(s, sizeof s, "seek %.2f", startpos);
				run(s);
			}
			startpos = 0;
			if (!usedpre) {          /* keep what yt-dlp found */
				char *u = mpv_get_property_string(mpv, "stream-open-filename");
				char *ua = mpv_get_property_string(mpv, "user-agent");
				if (starts(u, "http") || starts(u, "edl://"))
					addlookup(now.id, u, ua);
				mpv_free(u);
				mpv_free(ua);
			}
			mpv_set_property_string(mpv, "start", "none");
			remember();
			lookahead();
		} else if (e->event_id == MPV_EVENT_END_FILE) {
			mpv_event_end_file *f = e->data;
			if (!hasnow)
				continue;
			if (f->reason == MPV_END_FILE_REASON_EOF)
				advance(1);
			else if (f->reason == MPV_END_FILE_REASON_ERROR) {
				if (usedpre) {   /* stale link: ask yt-dlp again */
					int l = link_(now.id);
					if (l >= 0)
						set(&links[l].id, NULL);
					startpos = pos;
					load(1);
					continue;
				}
				loaded = 0;
				char *bad = fmt("%s/%s.mka", cachedir, now.id);
				int dropped = CACHEMB > 0 && !unlink(bad);
				free(bad);
				if (dropped) {     /* a damaged copy: fetch it again */
					set(&keepid, NULL);
					startpos = pos;
					load(0);
					continue;
				}
				if (strstr(mpverr, "not a bot")) {
					botcheck();
					continue;
				}
				say(1, "can't play %s: %s", now.title, *mpverr ? mpverr : mpv_error_string(f->error));
				if (++fails < 3 && cur + 1 < Q.n)
					play(cur + 1, 0);
				else {
					fails = 0;
					paused = 1;
				}
			}
		}
	}
}

static void
mpvinit(char **opt, int nopt)
{
	if (!(mpv = mpv_create()))
		die("can't start libmpv");
	mpv_set_option_string(mpv, "ytdl", "yes");
	mpv_set_option_string(mpv, "ytdl-format", format);
	char *so = fmt("ytdl_hook-ytdl_path=%s", ytdlp);
	mpv_set_option_string(mpv, "script-opts", so);
	free(so);
	for (size_t i = 0; i < LEN(mpvopts); i++)
		if (mpv_set_option_string(mpv, mpvopts[i][0], mpvopts[i][1]) < 0)
			die("bad mpv option in config.h: %s", mpvopts[i][0]);
	for (int i = 0; i < nopt; i++) {
		char *eqs = strchr(opt[i], '=');
		if (eqs)
			*eqs = 0;
		if (mpv_set_option_string(mpv, opt[i], eqs ? eqs + 1 : "yes") < 0)
			die("bad mpv option: %s", opt[i]);
	}
	if (mpv_initialize(mpv) < 0)
		die("can't initialise libmpv");
	mpv_request_log_messages(mpv, "error");
	mpv_observe_property(mpv, 0, "time-pos", MPV_FORMAT_DOUBLE);
	mpv_observe_property(mpv, 0, "duration", MPV_FORMAT_DOUBLE);
	mpv_observe_property(mpv, 0, "paused-for-cache", MPV_FORMAT_FLAG);
	mpv_set_wakeup_callback(mpv, mpvwake, NULL);
}

/* ---- commands ---- */

static int isprog(const View *v) { return v && v == queue(); }

static void
range(View *v, int *a, int *b)           /* [a, b): visual selection or count */
{
	*a = v->sel;
	*b = v->sel + MAX(count, 1);
	if (visual >= 0) {
		*a = MIN(visual, v->sel);
		*b = MAX(visual, v->sel) + 1;
	}
	*b = MIN(*b, v->l.n);
	visual = -1;
}

/* songs the next action applies to: the range, or what is playing */
static List
picked(void)
{
	List r = {0};
	View *v = top();
	int a, b;
	if (tab == Lyrics || !v || !v->l.n) {
		if (hasnow)
			push(&r, itemdup(&now));
		return r;
	}
	range(v, &a, &b);
	for (; a < b; a++)
		if (v->l.v[a].kind == Song)
			push(&r, itemdup(&v->l.v[a]));
	return r;
}

static void
move(int d)
{
	View *v = top();
	int i, dir = d < 0 ? -1 : 1;
	if (tab == Lyrics) {
		lyoff += d;
		return;
	}
	if (!v || !v->l.n)
		return;
	i = CLAMP(v->sel + d, 0, v->l.n - 1);
	while (i >= 0 && i < v->l.n && v->l.v[i].kind == Head)
		i += dir;
	if (i < 0)
		v->top = 0;
	else if (i < v->l.n)
		v->sel = i;
	more(v);
}

static int listh(void) { return MAX(H - 9, 1); }

static void c_down(const char *a) { move(MAX(count, 1)); }
static void c_up(const char *a) { move(-MAX(count, 1)); }
static void c_scroll(const char *a) { move((int)(atof(a) * listh() * MAX(count, 1))); }
static void c_center(const char *a) { if (top()) top()->top = MAX(0, top()->sel - listh() / 2); }

static void
c_top(const char *a)
{
	View *v = top();
	if (tab == Lyrics)
		lyoff = -9999;
	else if (v) {
		v->sel = count ? count - 1 : 0;
		v->top = 0;
		fixsel(v);
	}
}

static void
c_bottom(const char *a)
{
	View *v = top();
	if (tab == Lyrics)
		lyoff = 9999;
	else if (v) {
		v->sel = count ? count - 1 : v->l.n - 1;
		fixsel(v);
		more(v);
	}
}

static void
settab(int t)
{
	tab = (t + NTab) % NTab;
	visual = -1;
	needlyrics();
	if (tab == Search && !depth[Search])
		run("prompt search ");
}

static void c_tabnext(const char *a) { settab(count ? count - 1 : tab + 1); }
static void c_tabprev(const char *a) { settab(tab - 1); }

static const char *tabname[] = { "home", "search", "queue", "library", "lyrics" };

static void
c_tab(const char *a)
{
	for (int i = 0; i < NTab; i++)
		if (!strcmp(a, tabname[i]))
			settab(i);
}

static void
c_open(const char *a)
{
	View *v = top();
	Item *i;
	if (tab == Lyrics || !v)
		return;
	if (v->err && v->browse) {
		loadpage(v);
		return;
	}
	if (!v->l.n)
		return;
	visual = -1;
	i = &v->l.v[v->sel];
	if (i->kind == Page)
		openpage(tab, i);
	else if (i->kind == File) {
		View *n = pushview(tab, sdup(i->title));
		n->file = sdup(i->id);
		n->whole = 1;
		loadfile(n);
		if (!n->l.n)
			n->err = sdup("Nothing here yet.");
	} else if (i->kind == Song && isprog(v))
		play(v->sel, 0);
	else if (i->kind == Song) {
		int at = 0;
		snapshot();
		listfree(&Q);
		cur = -1;
		if (v->whole) {
			for (int k = 0; k < v->l.n && (v->l.v[k].kind == Song || !v->browse); k++) {
				if (k == v->sel)
					at = Q.n;
				if (v->l.v[k].kind == Song)
					push(&Q, itemdup(&v->l.v[k]));
			}
			if (v->sel >= Q.n && !v->file) {   /* below the track list */
				listfree(&Q);
				push(&Q, itemdup(i));
				at = 0;
			}
		} else
			push(&Q, itemdup(i));
		queue()->sel = at;
		play(at, 0);
	}
}

static void
c_back(const char *a)
{
	if (visual >= 0)
		visual = -1;
	else if (depth[tab] > 1)
		viewfree(tabs[tab][--depth[tab]]);
}

static void
c_playing(const char *a)
{
	tab = Queue;
	queue()->sel = MAX(cur, 0);
	c_center("");
}

static void
golink(int album)
{
	View *v = top();
	Item *s = tab != Lyrics && v && v->l.n ? &v->l.v[v->sel] : hasnow ? &now : NULL;
	Item i = { .kind = Page };
	if (s && s->kind == Song) {
		i.id = sdup(album ? s->bid : s->aid);
		i.title = sdup(S(album ? s->album : s->artist));
	}
	if (i.id)
		openpage(tab == Queue || tab == Lyrics ? Search : tab, &i);
	else
		say(1, "YouTube didn't link %s here", album ? "an album" : "an artist");
	itemfree(&i);
}

static void c_artist(const char *a) { golink(0); }
static void c_album(const char *a) { golink(1); }

static void
enqueue(int next)
{
	View *v = top();
	if (v && tab != Lyrics && v->l.n && visual < 0 && v->l.v[v->sel].kind == Page) {
		Item *i = &v->l.v[v->sel];
		say(0, "fetching %s", i->title);
		start(JPage, 0, next ? ThenNext : ThenAppend, i->id, i->par);
		return;
	}
	if (v && tab != Lyrics && v->l.n && visual < 0 && v->l.v[v->sel].kind == File) {
		List l = loadlist(v->l.v[v->sel].id);
		snapshot();
		say(0, "%d songs queued", addsongs(&l, next ? cur + 1 : Q.n));
		listfree(&l);
	} else {
		int many = visual >= 0;
		List l = picked();
		if (!l.n)
			return;
		snapshot();
		addsongs(&l, next ? cur + 1 : Q.n);
		if (l.n == 1)
			say(0, "%s: %s", next ? "next" : "queued", l.v[0].title);
		else
			say(0, "%d songs queued", l.n);
		listfree(&l);
		if (!many)
			move(1);
	}
	if (!hasnow && Q.n)
		play(cur + 1, 0);
	else
		lookahead();
}

static void c_append(const char *a) { enqueue(0); }
static void c_playnext(const char *a) { enqueue(1); }
static void c_visual(const char *a) { visual = visual >= 0 || !top() ? -1 : top()->sel; }

static void
osc52(const char *s)                     /* set the terminal's clipboard */
{
	static const char b[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t n = strlen(s);
	printf("\033]52;c;");
	for (size_t i = 0; i < n; i += 3) {
		unsigned long v = (unsigned char)s[i] << 16 |
			(i + 1 < n ? (unsigned char)s[i + 1] << 8 : 0) | (i + 2 < n ? (unsigned char)s[i + 2] : 0);
		putchar(b[v >> 18]);
		putchar(b[v >> 12 & 63]);
		putchar(i + 1 < n ? b[v >> 6 & 63] : '=');
		putchar(i + 2 < n ? b[v & 63] : '=');
	}
	printf("\a");
	fflush(stdout);
}

static void
c_yank(const char *a)
{
	List l = picked();
	char *s = NULL;
	if (!l.n)
		return;
	for (int i = 0; i < l.n; i++) {
		cat(&s, i ? "\n" : "");
		cat(&s, "https://music.youtube.com/watch?v=");
		cat(&s, l.v[i].id);
	}
	osc52(s);
	say(0, l.n == 1 ? "yanked %s" : "yanked %s and %d more", s, l.n - 1);
	if (l.n > 1)
		say(0, "yanked %d songs", l.n);
	free(s);
	listfree(&reg);
	reg = l;
}

static void
rmplaylist(void)
{
	View *v = tabs[Library][0];
	Item *i = &v->l.v[v->sel];
	if (i->kind != File)
		return;
	if (unlink(i->id))
		say(1, "can't delete %s: %s", i->title, strerror(errno));
	else
		say(0, "deleted %s", i->title);
	loadlibrary();
}

static void
c_delete(const char *arg)
{
	View *v = top();
	int a, b, q = isprog(v);
	if (tab == Lyrics || !v || !v->l.n)
		return;
	if (v == tabs[Library][0] && strstr(v->l.v[v->sel].id, "/playlists/")) {
		say(0, "delete playlist %s? y/n", v->l.v[v->sel].title);
		confirmed = rmplaylist;
		prompting = 'y';
		return;
	}
	if ((!q && !v->file) || ishistory(v)) {
		say(1, "read only");
		return;
	}
	if (q)
		snapshot();
	range(v, &a, &b);
	listfree(&reg);
	for (int n = b - a; n > 0; n--) {
		push(&reg, itemdup(&v->l.v[a]));
		if (q)
			qremove(a);
		else
			removeat(&v->l, a);
	}
	v->sel = a;
	fixsel(v);
	if (q)
		lookahead();
	else if (savelist(v->file, &v->l)) {
		char *f = datafile("favourites.tsv");
		if (eq(f, v->file)) {
			listfree(&fav);
			fav = listdup(&v->l);
		}
		free(f);
		loadlibrary();
	}
	say(0, reg.n == 1 ? "1 song removed, p puts it back" : "%d songs removed, p puts them back", reg.n);
}

static void
c_paste(const char *a)
{
	View *v = top();
	int at;
	if (!reg.n || !v) {
		say(1, "nothing yanked");
		return;
	}
	if (v->file && !ishistory(v)) {
		at = v->l.n ? v->sel + 1 : 0;
		for (int i = 0; i < reg.n; i++)
			insert(&v->l, at + i, itemdup(&reg.v[i]));
		set(&v->err, NULL);
		if (savelist(v->file, &v->l)) {
			char *f = datafile("favourites.tsv");
			if (eq(f, v->file)) {
				listfree(&fav);
				fav = listdup(&v->l);
			}
			free(f);
			loadlibrary();
		}
		v->sel = at;
		return;
	}
	snapshot();
	at = isprog(v) ? (Q.n ? v->sel + 1 : 0) : cur + 1;
	addsongs(&reg, at);
	if (isprog(v))
		v->sel = at;
	say(0, "%d song%s pasted", reg.n, reg.n == 1 ? "" : "s");
	lookahead();
}

static void
c_shift(const char *arg)
{
	View *v = top();
	int d = atoi(arg) * MAX(count, 1), to;
	if (!v || tab == Lyrics || !v->l.n || (!isprog(v) && !v->file) || ishistory(v))
		return;
	to = CLAMP(v->sel + d, 0, v->l.n - 1);
	if (isprog(v))
		snapshot();
	for (int s = to > v->sel ? 1 : -1; v->sel != to; v->sel += s) {
		Item t = v->l.v[v->sel];
		v->l.v[v->sel] = v->l.v[v->sel + s];
		v->l.v[v->sel + s] = t;
		if (isprog(v))
			cur = cur == v->sel ? cur + s : cur == v->sel + s ? cur - s : cur;
	}
	if (v->file)
		savelist(v->file, &v->l);
	else
		lookahead();
}

static void
c_undo(const char *a)
{
	List l;
	int c = cur;
	if (!undoset) {
		say(0, "nothing to undo");
		return;
	}
	l = Q;
	Q = undo;
	undo = l;
	cur = undocur;
	undocur = c;
	/* the track keeps playing; find it again in the restored queue */
	if (hasnow && !(cur >= 0 && cur < Q.n && eq(Q.v[cur].id, now.id))) {
		int i = indexof(&Q, now.id);
		if (i >= 0)
			cur = i;
	}
	gone = hasnow && !(cur >= 0 && cur < Q.n && eq(Q.v[cur].id, now.id));
	fixsel(queue());
	say(0, "queue restored, u again to redo");
	lookahead();
}

static void
c_fav(const char *a)
{
	List l = picked();
	char *f = datafile("favourites.tsv");
	int add = 0;
	for (int i = 0; i < l.n; i++)
		add |= indexof(&fav, l.v[i].id) < 0;
	for (int i = 0; i < l.n; i++) {
		int at = indexof(&fav, l.v[i].id);
		if (add && at < 0)
			insert(&fav, 0, itemdup(&l.v[i]));
		else if (!add && at >= 0)
			removeat(&fav, at);
	}
	if (l.n && savelist(f, &fav)) {
		filechanged(f);
		if (l.n == 1)
			say(0, "%s %s", add ? "♥" : "unfavourited", l.v[0].title);
		else
			say(0, "%d songs %s", l.n, add ? "favourited" : "unfavourited");
	}
	free(f);
	listfree(&l);
}

static char *
playlistpath(const char *n)
{
	if (!*n || *n == '.' || strchr(n, '/')) {
		say(1, "give the playlist a name without / or a leading dot");
		return NULL;
	}
	return fmt("%s/playlists/%s.tsv", datadir, n);
}

static void
c_addto(const char *a)
{
	char *p = playlistpath(a);
	if (!p)
		return;
	List l = picked(), old = loadlist(p);
	for (int i = 0; i < l.n; i++)
		push(&old, itemdup(&l.v[i]));
	if (l.n && savelist(p, &old)) {
		filechanged(p);
		say(0, "%d song%s added to %s", l.n, l.n == 1 ? "" : "s", a);
	}
	listfree(&l);
	listfree(&old);
	free(p);
}

static void
dosave(const char *a, int force)
{
	char *p = playlistpath(a);
	if (!p)
		return;
	if (!force && !access(p, F_OK))
		say(1, "%s exists, use :save! to replace it", a);
	else if (savelist(p, &Q)) {
		filechanged(p);
		say(0, "queue saved as %s", a);
	}
	free(p);
}

static void c_save(const char *a) { dosave(a, 0); }
static void c_savef(const char *a) { dosave(a, 1); }

static void
c_radio(const char *a)
{
	List l = picked();
	if (l.n) {
		snapshot();
		listfree(&Q);
		push(&Q, itemdup(&l.v[0]));
		play(0, 0);
		radio(0);
		say(0, "radio from %s", l.v[0].title);
	}
	listfree(&l);
}

static void
c_write(const char *a)
{
	List l = picked();
	for (int i = 0; i < l.n && i < 20; i++)
		start(JDownload, 0, 0, l.v[i].id, l.v[i].title);
	if (l.n > 20)
		say(1, "20 downloads at a time; taking the first 20");
	else if (l.n)
		say(0, "downloading %s%s", l.v[0].title, l.n > 1 ? " and others" : "");
	listfree(&l);
}

static void
setpause(int p)
{
	if (!hasnow) {
		if (Q.n)
			play(isprog(top()) && tab == Queue ? queue()->sel : MAX(cur, 0), 0);
		return;
	}
	paused = p;
	if (!loaded && !p)
		load(0);                 /* restored from last time, or failed */
	else
		mpv_set_property_string(mpv, "pause", p ? "yes" : "no");
}

static void c_pause(const char *a) { setpause(!paused); }
static void c_play(const char *a) { setpause(0); }
static void c_stop(const char *a) { stop(); }
static void c_next(const char *a) { if (hasnow || Q.n) advance(0); }

static void
c_prev(const char *a)
{
	if (pos > 5 || cur <= 0)
		run("seek 0");
	else
		play(cur - 1, 0);
}

static void
c_seek(const char *a)
{
	int rel = *a == '+' || *a == '-';
	double t = 0;
	const char *s = a + rel;
	for (; *s; s++) {
		t = t * 60 + atof(s);
		if (!(s = strchr(s, ':')))
			break;
	}
	if (!hasnow)
		return;
	if (rel)
		t = pos + (*a == '-' ? -t : t) * MAX(count, 1);
	t = MAX(t, 0);
	if (dur > 0 && t >= dur) {
		advance(0);
		return;
	}
	char n[32];
	snprintf(n, sizeof n, "%.2f", t);
	const char *cmd[] = { "seek", n, "absolute", NULL };
	if (loaded)
		mpv_command_async(mpv, 0, cmd);
	else
		startpos = t;
	pos = t;
}

static void
setvol(int v)
{
	volume = CLAMP(v, 0, 100);
	char s[8];
	snprintf(s, sizeof s, "%d", volume);
	mpv_set_property_string(mpv, "volume", s);
}

static void c_vol(const char *a) { setvol(*a == '+' || *a == '-' ? volume + atoi(a) * MAX(count, 1) : atoi(a)); }

static void
c_mute(const char *a)
{
	muted = !muted;
	mpv_set_property_string(mpv, "mute", muted ? "yes" : "no");
}

static void
c_speed(const char *a)
{
	speed = CLAMP(atof(a), 0.25, 4);
	mpv_set_property_string(mpv, "speed", a);
}

static void
c_shuffle(const char *a)                 /* what is still to come */
{
	snapshot();
	for (int i = Q.n - 1; i > cur + 1; i--) {
		int k = cur + 1 + random() % (i - cur);
		Item t = Q.v[i];
		Q.v[i] = Q.v[k];
		Q.v[k] = t;
	}
	say(0, "shuffled what's next, u undoes");
	prefetch();
}

static void
c_repeat(const char *a)
{
	static const char *n[] = { "repeat off", "repeat queue", "repeat this song" };
	repeat = (repeat + 1) % 3;
	say(0, "%s", n[repeat]);
}

static void
c_autoplay(const char *a)
{
	autoplay = !autoplay;
	say(0, "autoplay %s", autoplay ? "on" : "off");
	lookahead();
}

static void
c_sleep(const char *a)
{
	int m = atoi(a);
	sleepat = m > 0 ? time(NULL) + m * 60 : 0;
	if (m > 0)
		say(0, "pausing in %d minutes", m);
	else
		say(0, "sleep timer off");
}

static void
c_clear(const char *a)
{
	snapshot();
	while (Q.n)
		qremove(Q.n - 1);
	queue()->sel = 0;
	say(0, "queue cleared, u undoes");
}

static void
c_url(const char *a)
{
	const char *p;
	char id[128] = "";
	if ((p = strstr(a, "list=")))
		sscanf(p + 5, "%127[A-Za-z0-9_-]", id);
	if (*id) {
		char *b = fmt("VL%s", id);
		Item i = { .kind = Page, .id = b, .title = id };
		openpage(Search, &i);
		free(b);
		return;
	}
	if ((p = strstr(a, "v=")) || (p = strstr(a, "e/")))    /* watch?v=, youtu.be/ */
		sscanf(p + 2, "%127[A-Za-z0-9_-]", id);
	if (*id) {
		say(0, "opening");
		start(JOpen, 0, 0, id, NULL);
	} else
		say(1, "not a YouTube link");
}

static void
c_search(const char *a)
{
	if (starts(a, "http"))
		c_url(a);
	else
		search(a);
}

static void
setfilter(int f)
{
	View *v = depth[Search] ? tabs[Search][0] : NULL;
	if (tab != Search || !v || !v->query || depth[Search] > 1)
		return;
	filter = f % LEN(filters);
	char *q = sdup(v->query);
	search(q);
	free(q);
}

static void c_filter(const char *a) { setfilter(filter + 1); }

static void
suggest(void)
{
	const char *q = input + 7;
	if (!starts(input, "search ") || strlen(q) < 2 || starts(q, "http")) {
		listfree(&sug);
		sugsel = -1;
		return;
	}
	if (sugbusy) {
		sugdirty = 1;
		return;
	}
	sugbusy = 1;
	sugdirty = 0;
	start(JSuggest, 0, 0, q, NULL);
}

static void
c_prompt(const char *a)
{
	prompting = ':';
	snprintf(input, sizeof input, "%s", a);
	listfree(&sug);
	sugsel = -1;
	*msg = 0;
}

static void
c_find(const char *a)
{
	if (!top() || tab == Lyrics)
		return;
	prompting = '/';
	*input = *msg = 0;
	findorig = top()->sel;
}

static int
findfrom(int from, int dir)
{
	View *v = top();
	int n = v ? v->l.n : 0;
	if (!*findstr || tab == Lyrics)
		return 0;
	for (int k = 0; k < n; k++) {
		int i = ((from + dir * k) % n + n) % n;
		Item *it = &v->l.v[i];
		if (it->kind != Head && (strcasestr(S(it->title), findstr) ||
		    strcasestr(S(it->artist), findstr) || strcasestr(S(it->album), findstr))) {
			v->sel = i;
			return 1;
		}
	}
	return 0;
}

static void c_findnext(const char *a) { if (top() && !findfrom(top()->sel + 1, 1)) say(1, "not found: %s", findstr); }
static void c_findprev(const char *a) { if (top() && !findfrom(top()->sel - 1, -1)) say(1, "not found: %s", findstr); }
static void c_side(const char *a) { side = (side + 1) % SideLast; needlyrics(); }
static void c_redraw(const char *a) { resized = 1; }
static void c_quit(const char *a) { running = 0; }

static void
setmouse(int on)
{
	/* clicks, drags and the wheel, in the SGR format */
	fputs(on ? "\033[?1000h\033[?1002h\033[?1006h" : "\033[?1006l\033[?1002l\033[?1000l", stdout);
	fflush(stdout);
}

static void
c_mouse(const char *a)
{
	mouse = !mouse;
	setmouse(mouse);
	say(0, "mouse %s", mouse ? "on" : "off");
}

static void
c_set(const char *a)                     /* any mpv property */
{
	char k[64], v[256];
	if (sscanf(a, "%63s %255[^\n]", k, v) != 2 || mpv_set_property_string(mpv, k, v) < 0)
		say(1, "usage: set mpv-property value");
}

static void c_help(const char *a);

static const Cmd cmds[] = {
	{ "down", c_down, "down" }, { "up", c_up, "up" },
	{ "top", c_top, "first line, or line N" }, { "bottom", c_bottom, "last line, or line N" },
	{ "scroll", c_scroll, "scroll by pages" }, { "center", c_center, "centre the cursor" },
	{ "open", c_open, "play or open" }, { "back", c_back, "back" },
	{ "tabnext", c_tabnext, "next tab, or tab N" }, { "tabprev", c_tabprev, "previous tab" },
	{ "tab", c_tab, "go to tab" }, { "playing", c_playing, "show the playing track" },
	{ "artist", c_artist, "go to artist" }, { "album", c_album, "go to album" },
	{ "search", c_search, "search YouTube Music, or paste a link" },
	{ "filter", c_filter, "search: songs, albums, artists..." },
	{ "prompt", c_prompt, "type a command" },
	{ "find", c_find, "find in this list" },
	{ "findnext", c_findnext, "next match" }, { "findprev", c_findprev, "previous match" },
	{ "visual", c_visual, "select a range" },
	{ "append", c_append, "add to the queue" }, { "playnext", c_playnext, "play next" },
	{ "delete", c_delete, "remove from queue or playlist" },
	{ "yank", c_yank, "yank songs and copy their links" }, { "paste", c_paste, "paste after the cursor" },
	{ "shift", c_shift, "move the song" }, { "undo", c_undo, "undo or redo the last queue change" },
	{ "fav", c_fav, "favourite" }, { "addto", c_addto, "add to playlist NAME" },
	{ "save", c_save, "save the queue as playlist NAME" }, { "save!", c_savef, "same, replacing it" },
	{ "radio", c_radio, "start radio from this song" }, { "w", c_write, "download" },
	{ "pause", c_pause, "play or pause" }, { "play", c_play, "play" }, { "stop", c_stop, "stop" },
	{ "next", c_next, "next track" }, { "prev", c_prev, "restart, or previous track" },
	{ "seek", c_seek, "seek +N, -N or M:SS" }, { "vol", c_vol, "volume +N, -N or N" },
	{ "mute", c_mute, "mute" }, { "speed", c_speed, "playback speed" },
	{ "shuffle", c_shuffle, "shuffle what's next" }, { "repeat", c_repeat, "repeat off, queue, song" },
	{ "autoplay", c_autoplay, "continue with radio when the queue ends" },
	{ "sleep", c_sleep, "pause after N minutes, 0 cancels" },
	{ "clear", c_clear, "empty the queue" }, { "side", c_side, "side pane: up next, lyrics, off" },
	{ "set", c_set, "set an mpv property" }, { "redraw", c_redraw, "redraw" },
	{ "mouse", c_mouse, "mouse on or off" }, { "help", c_help, "this list" }, { "q", c_quit, "quit" },
};

static void
c_help(const char *a)
{
	View *v = pushview(tab == Lyrics || tab == Queue ? (tab = Home) : tab, sdup("Keys and commands"));
	v->sub = sdup("h goes back");
	push(&v->l, (Item){ .kind = Head, .title = sdup("Commands work after : and from the shell with hum -c") });
	for (size_t i = 0; i < LEN(cmds); i++) {
		char *k = NULL;
		for (size_t n = 0; n < LEN(keys); n++) {
			size_t l = strcspn(keys[n].cmd, " ");
			if (strlen(cmds[i].name) == l && !strncmp(keys[n].cmd, cmds[i].name, l)
			    && !strstr(keys[n].cmd, "prompt ")) {
				cat(&k, k ? "  " : "");
				cat(&k, keys[n].seq);
			} else if (starts(keys[n].cmd, "prompt ") && starts(keys[n].cmd + 7, cmds[i].name)
			    && keys[n].cmd[7 + strlen(cmds[i].name)] == ' ') {
				cat(&k, k ? "  " : "");
				cat(&k, keys[n].seq);
			}
		}
		push(&v->l, (Item){ .kind = Info, .title = k ? k : sdup(""), .artist = sdup(cmds[i].help),
			.album = fmt(":%s", cmds[i].name) });
	}
	fixsel(v);
}

static void
run(const char *line)
{
	size_t n = strcspn(line, " ");
	const char *arg = line[n] ? line + n + 1 : "";
	if (!*line)
		return;
	if (isdigit((unsigned char)*line)) {
		count = atoi(line);
		c_top("");
		return;
	}
	for (size_t i = 0; i < LEN(cmds); i++)
		if (strlen(cmds[i].name) == n && !strncmp(cmds[i].name, line, n)) {
			cmds[i].fn(arg);
			return;
		}
	say(1, "no command %.*s", (int)n, line);
}

/* ---- drawing: fill a grid of cells, send the ones that changed ---- */

/* draw s in at most w cells; returns cells used */
static int
put(int y, int x, int w, int st, const char *s)
{
	mbstate_t ps = {0};
	int used = 0;
	Cell *last = NULL;
	if (y < 0 || y >= H || !s)
		return 0;
	w = MIN(w, W - x);
	for (size_t left = strlen(s), n; left; s += n, left -= n) {
		wchar_t c;
		n = mbrtowc(&c, s, left, &ps);
		if (n == 0 || n > left) {        /* broken UTF-8 */
			memset(&ps, 0, sizeof ps);
			n = 1;
			c = L'?';
		}
		int cw = wcwidth(c);
		if (cw < 0)
			continue;                /* control characters never reach the tty */
		if (cw == 0) {
			if (last && last->n + n < sizeof last->s) {
				memcpy(last->s + last->n, s, n);
				last->n += n;
			}
			continue;
		}
		if (used + cw > w) {
			if (last && w > 0) {
				if (last->w == 2)
					last[1] = (Cell){ " ", 1, 1, st };
				*last = (Cell){ "…", 3, 1, st };
			}
			return used;
		}
		last = &scr[y * W + x + used];
		*last = (Cell){ .n = n, .w = cw, .st = st };
		if (c == L'?' && n == 1) last->s[0] = '?';
		else memcpy(last->s, s, n);
		if (cw == 2)
			last[1] = (Cell){ .st = st };
		used += cw;
	}
	return used;
}

static int
width(const char *s)
{
	mbstate_t ps = {0};
	int w = 0;
	for (size_t left = strlen(S(s)), n; left; s += n, left -= n) {
		wchar_t c;
		n = mbrtowc(&c, s, left, &ps);
		if (n == 0 || n > left) {
			memset(&ps, 0, sizeof ps);
			n = 1;
			w++;
		} else
			w += MAX(wcwidth(c), 0);
	}
	return w;
}

static int putr(int y, int x, int st, const char *s) { return put(y, x - width(s), W, st, s); }

static void
zone(int y, int x, int w, int kind, int arg, const char *cmd)
{
	if (nzones < (int)LEN(zones))
		zones[nzones++] = (Zone){ y, x, w, kind, arg, cmd };
}

static void
flush(void)
{
	int st = -1, cx = -1, cy = -1, any = 0;
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			Cell *c = &scr[y * W + x], *o = &old[y * W + x];
			if (c->w == 0 || !memcmp(c, o, sizeof *c))
				continue;
			if (!any++)
				fputs("\033[?2026h", stdout);
			if (cx != x || cy != y)
				printf("\033[%d;%dH", y + 1, x + 1);
			if (c->st != st) {
				st = c->st;
				printf("\033[0;%s%s%sm", style[st & StyleMask], st & (SelBg | VisBg) ? ";" : "",
					st & VisBg ? visbg : st & SelBg ? selbg : "");
			}
			fwrite(c->s, 1, c->n, stdout);
			/* terminals disagree on some widths: place the next cell explicitly */
			cx = c->n > 1 ? -1 : x + 1;
			cy = y;
		}
	if (any)
		fputs("\033[0m\033[?2026l", stdout);
	fflush(stdout);
	memcpy(old, scr, W * H * sizeof *scr);
}

static void
clock_(char *b, size_t n, double t)
{
	int s = MAX(t, 0);
	if (s >= 3600)
		snprintf(b, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
	else
		snprintf(b, n, "%d:%02d", s / 60, s % 60);
}

static int
seconds(const char *s)                   /* "1:02:03" */
{
	int t = 0;
	for (s = S(s); *s; s += strspn(s, ":")) {
		t = t * 60 + atoi(s);
		s += strcspn(s, ":");
	}
	return t;
}

static const char *
spinner(void)
{
	static const char *f[] = { "⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏" };
	return f[spin % LEN(f)];
}

static void
drawrow(View *v, int i, int y, int x, int w)
{
	Item *it = &v->l.v[i];
	int sel = i == v->sel, bg = 0, song = it->kind == Song;
	int vis = visual >= 0 && i >= MIN(visual, v->sel) && i <= MAX(visual, v->sel);
	int playing = song && hasnow && (isprog(v) ? i == cur && !gone : eq(it->id, now.id));
	char num[16];

	if (it->kind == Head) {
		put(y, x + 2, w - 2, Heading, S(it->title));
		return;
	}
	bg = vis ? VisBg : sel ? SelBg : 0;
	if (bg)
		for (int k = 0; k < w; k++)
			put(y, x + k, 1, bg, " ");
	if (sel)
		put(y, x, 1, Accent | bg, "▎");
	if (it->kind == Info) {
		put(y, x + 2, 18, Bold | bg, it->title);
		int n = put(y, x + 22, w - 24, bg, it->artist);
		if (w - 24 - n > 12)
			putr(y, x + w - 2, Dim | bg, it->album);
		return;
	}
	int faint = bg ? Dim : Faint;    /* faint text drowns on a lit row */
	int lead = song && (v->whole || isprog(v)) ? 6 : 2;
	if (lead > 2) {
		int n = relnum && i != v->sel ? abs(i - v->sel) : i + 1;
		snprintf(num, sizeof num, "%d", n);
		if (!playing)
			putr(y, x + 5, faint | bg, num);
	}
	if (playing)
		put(y, x + (lead > 2 ? 4 : 0), 1, Accent | bg, paused ? "‖" : "▶");
	int past = isprog(v) && i < cur;
	int ts = playing ? AccentB : past ? Dim : song ? sel ? Bold : Norm : Norm;
	int rest = w - lead - 10;       /* room for heart and time */
	if (!song) {
		int n = put(y, x + lead, MAX(w * 55 / 100, 10), ts | bg | (sel ? Bold : 0), it->title);
		int col = MAX(w * 45 / 100, n + lead + 2);
		if (it->artist)
			put(y, x + col, w - col - 2, Dim | bg, it->artist);
		return;
	}
	int wt = rest, wa = 0, wb = 0;
	if (rest >= 78 && !starts(v->browse, "MPREb")) {
		wt = rest * 42 / 100;
		wa = rest * 28 / 100;
		wb = rest - wt - wa;
	} else if (rest >= 36) {
		wt = rest * 58 / 100;
		wa = rest - wt;
	}
	put(y, x + lead, wt - 2, ts | bg, it->title);
	if (wa)
		put(y, x + lead + wt, wa - 2, Dim | bg, it->artist);
	if (wb)
		put(y, x + lead + wt + wa, wb - 2, faint | bg, it->album);
	if (indexof(&fav, it->id) >= 0)
		put(y, x + w - 9, 1, Accent | bg, "♥");
	if (it->dur)
		putr(y, x + w - 2, Dim | bg, it->dur);
}

static void
drawlist(View *v, int y, int x, int w, int h)
{
	if (v->sel < v->top)
		v->top = v->sel;
	if (v->sel >= v->top + h)
		v->top = v->sel - h + 1;
	/* keep the heading above the first entry in sight */
	while (v->top > 0 && v->top == v->sel && v->l.v[v->top - 1].kind == Head)
		v->top--;
	v->top = CLAMP(v->top, 0, MAX(v->l.n - h, 0));
	if (!v->l.n) {
		if (v->loading) {
			put(y, x + 2, 2, Accent, spinner());
			put(y, x + 4, w - 4, Dim, "loading");
		} else if (v->err) {
			put(y, x + 2, w - 4, Dim, v->err);
			if (v->browse && strcmp(v->err, "Nothing here."))
				put(y + 1, x + 2, w - 4, Faint, "enter tries again");
		} else if (isprog(v))
			put(y, x + 2, w - 4, Dim, "The queue is empty. Press s to search, a to add songs.");
		return;
	}
	for (int i = 0; i < h && v->top + i < v->l.n; i++) {
		drawrow(v, v->top + i, y + i, x, w);
		if (v->l.v[v->top + i].kind != Head)
			zone(y + i, x, w, ZRow, v->top + i, NULL);
	}
	if (v->l.n > h) {
		int th = MAX(h * h / v->l.n, 1), ty = (h - th) * v->top / (v->l.n - h);
		for (int i = 0; i < th; i++)
			put(y + ty + i, x + w - 1, 1, Faint, "▐");
	}
	if (v->loading)
		put(y + h - 1, x + 2, 1, Accent, spinner());
}

static int
curline(void)
{
	int c = -1;
	for (int i = 0; lytimed && i < nly && ly[i].ms <= pos * 1000 + 150; i++)
		c = i;
	return c;
}

/* one lyric line wrapped to w; draws when y0 <= y < y1; returns rows */
static int
wrapline(const char *s, int y, int y0, int y1, int x, int w, int st, int centre)
{
	int rows = 0;
	char buf[1024];
	while (*s || !rows) {
		size_t n = 0, sp = 0;
		while (s[n]) {
			size_t e = n + 1;
			while ((s[e] & 0xc0) == 0x80)
				e++;
			if (e >= sizeof buf)
				break;
			memcpy(buf, s, e);
			buf[e] = 0;
			if (width(buf) > w)
				break;
			if (s[n] == ' ')
				sp = n;
			n = e;
		}
		if (s[n] && sp)
			n = sp;
		if (s[n] && !n)
			n = strlen(s);           /* narrower than one glyph: give up */
		n = MIN(n, sizeof buf - 1);
		memcpy(buf, s, n);
		buf[n] = 0;
		if (y + rows >= y0 && y + rows < y1)
			put(y + rows, x + (centre ? (w - width(buf)) / 2 : 0), w, st, buf);
		s += n;
		while (*s == ' ')
			s++;
		rows++;
	}
	return rows;
}

static void
drawlyrics(int y, int x, int w, int h, int centre)
{
	int c = curline(), at = 0, total = 0, off, gap = centre ? 2 : 1;
	if (!hasnow || !nly) {
		const char *s = !hasnow ? "Nothing playing." : lybusy ? "loading" : S(lyerr);
		put(y, centre ? x + (w - width(s)) / 2 : x, w, Dim, s);
		return;
	}
	for (int i = 0; i < nly; i++) {
		if (i == c)
			at = total;
		total += wrapline(ly[i].s, 0, 0, 0, x, w, 0, 0) + gap - 1;
	}
	if (lytimed) {
		lyoff = CLAMP(lyoff, -at, MAX(total - at - 1, 0));
		off = at + lyoff - h * 2 / 5;
	} else
		off = lyoff = CLAMP(lyoff, 0, MAX(total - h, 0));
	for (int i = 0, r = -off; i < nly; i++)
		r += wrapline(ly[i].s, y + r, y, y + h, x, w,
			!lytimed ? Norm : i == c ? AccentB : i < c ? Faint : Dim, centre) + gap - 1;
}

static void
drawside(int y, int x, int w, int h)
{
	if (side == SideLyrics) {
		put(y, x, w, Heading, "Lyrics");
		drawlyrics(y + 2, x, w, h - 2, 0);
		return;
	}
	char n[64];
	put(y, x, w, Heading, "Up next");
	int left = Q.n - cur - 1;
	if (left > 0) {
		snprintf(n, sizeof n, "%d", left);
		putr(y, x + w, Faint, n);
	} else
		put(y + 2, x, w, Dim, radioing ? "finding something similar" : "nothing queued");
	for (int i = cur + 1, r = y + 2; i < Q.n && r + 1 < y + h; i++, r += 3) {
		put(r, x, w - 7, Norm, Q.v[i].title);
		if (Q.v[i].dur)
			putr(r, x + w, Faint, Q.v[i].dur);
		put(r + 1, x, w, Dim, Q.v[i].artist);
		zone(r, x, w, ZNext, i, NULL);
		zone(r + 1, x, w, ZNext, i, NULL);
	}
}

static void
drawplayer(int y)
{
	char a[16], b[16], r[128] = "";
	int x = 2, right = W - 2;
	if (!hasnow) {
		put(y, 2, W - 4, Dim, "Nothing playing");
	} else {
		snprintf(r, sizeof r, "%s%s%s", repeat == RepOne ? "repeat one   " : repeat ? "repeat   " : "",
			sleepat ? "sleep   " : "", !autoplay && !repeat ? "autoplay off   " : "");
	}
	size_t n = strlen(r);
	if (speed != 1)
		n += snprintf(r + n, sizeof r - n, "%gx   ", speed);
	snprintf(r + n, sizeof r - n, muted ? "muted" : "vol %d", volume);
	int rw = putr(y, right, Dim, r), vw = strlen(strrchr(r, ' ') && !muted ? strrchr(r, ' ') - 3 : "muted");
	zone(y, right - vw, vw, ZCmd, 0, "mute");
	right -= rw + 3;
	if (hasnow) {
		if (indexof(&fav, now.id) >= 0)
			put(y, right -= 1, 1, Accent, "♥"), right -= 2;
		zone(y, 0, right, ZCmd, 0, "pause");
		x += put(y, x, 1, Accent, !loaded && !paused ? spinner() : buffering ? spinner() : paused ? "‖" : "▶") + 1;
		x += put(y, x, right - x, Bold, now.title) + 2;
		if (now.artist && x < right)
			x += put(y, x, right - x, Dim, now.artist) + 2;
		if (now.album && x + 4 < right)
			put(y, x, right - x, Faint, now.album);
	}
	double at = dragpos >= 0 ? dragpos : pos;
	clock_(a, sizeof a, at);
	double len = dur > 0 ? dur : hasnow ? seconds(now.dur) : 0;
	clock_(b, sizeof b, len);
	y++;
	int la = MAX(width(a), width(b));
	putr(y, 2 + la, hasnow ? Norm : Faint, hasnow ? a : "0:00");
	putr(y, W - 2, hasnow ? Dim : Faint, b);
	int bx = 2 + la + 2, bw = W - 2 - width(b) - 2 - bx;
	/* half cell steps: ━ then ╸ */
	int half = len > 0 ? (int)(CLAMP(at / len, 0, 1) * bw * 2) : 0;
	if (hasnow)
		zone(y, bx, bw, ZBar, (int)len, NULL);
	for (int i = 0; i < bw; i++)
		if (i * 2 + 1 < half)       put(y, bx + i, 1, Accent, "━");
		else if (i * 2 < half)      put(y, bx + i, 1, Accent, "╸");
		else                        put(y, bx + i, 1, Faint, "─");
}

static void
draw(void)
{
	View *v = top();
	char s[64];
	int x = 2, sw = side && W >= sidemin && tab != Lyrics ? sidewidth : 0;
	int lw = W - 2 - (sw ? sw + 5 : 0), y = 4, h = H - y - 5;

	nzones = 0;
	for (int i = 0; i < W * H; i++)
		scr[i] = (Cell){ " ", 1, 1, 0 };
	if (W < 30 || H < 12) {
		put(0, 0, W, Dim, "make me bigger");
		flush();
		return;
	}
	for (int t = 0; t < NTab; t++) {
		static const char *go[] = { "tab home", "tab search", "tab queue", "tab library", "tab lyrics" };
		zone(0, x - 1, strlen(tabname[t]) + 2, ZCmd, 0, go[t]);
		x += put(0, x, W - x, t == tab ? AccentB : Dim, tabname[t]);
		if (t == Queue && Q.n) {
			snprintf(s, sizeof s, " %d", Q.n);
			x += put(0, x, W - x, Faint, s);
		}
		x += 3;
	}
	if (x < W - 5) {
		putr(0, W - 2, Faint, "? keys");
		zone(0, W - 8, 6, ZCmd, 0, "help");
	}
	if (tab == Lyrics)
		drawlyrics(2, MAX((W - 76) / 2, 2), MIN(76, W - 4), H - 7, 1);
	else if (v) {
		x = 2 + put(2, 2, lw * 2 / 3, Bold, v->title);
		if (v->query && depth[tab] == 1) {
			x += 3;
			for (size_t i = 0; i < LEN(filters); i++)
				if (x < lw) {
					int n = put(2, x, lw - x, (int)i == filter ? Accent : Faint, filters[i].name);
					zone(2, x, n, ZFilter, i, NULL);
					x += n + 2;
				}
		} else if (isprog(v) && Q.n) {
			long t = 0;
			for (int i = MAX(cur, 0); i < Q.n; i++)
				t += seconds(Q.v[i].dur);
			if (t >= 3600)
				snprintf(s, sizeof s, "%ld h %ld min left", t / 3600, t / 60 % 60);
			else
				snprintf(s, sizeof s, "%ld min left", t / 60);
			put(2, x + 3, lw - x - 3, Dim, s);
		} else if (v->sub)
			put(2, x + 3, lw - x - 3, Dim, v->sub);
		drawlist(v, y, 0, lw, h);
	} else
		put(2, 2, W - 4, Dim, "Press s to search.");
	if (sw) {
		for (int i = 2; i < H - 5; i++)
			put(i, lw + 2, 1, Faint, "│");
		drawside(2, lw + 5, sw, H - 7);
	}
	drawplayer(H - 4);
	y = H - 1;
	if (prompting == ':' || prompting == '/') {
		const char *label = prompting == '/' ? "/" : starts(input, "search ") ? "search " : ":";
		const char *text = input + (*label == 's' ? 7 : 0);
		int n = 2 + put(y, 2, 10, Accent, label), room = W - n - 3, skip = width(text) - room;
		while (skip-- > 0)
			do text++; while ((*text & 0xc0) == 0x80);
		n += put(y, n, room + 1, Norm, text);
		put(y, n, 1, Accent, "▏");
		int k = MIN(sug.n, h - 1), bw = MIN(W - 4, 60);
		for (int i = 0; i < k; i++) {
			int r = y - 1 - k + i, bg = i == sugsel ? VisBg : SelBg;
			for (int c = 0; c < bw; c++)
				put(r, 2 + c, 1, bg, " ");
			zone(r, 2, bw, ZSug, i, NULL);
			put(r, 4, bw - 4, (i == sugsel ? AccentB : Norm) | bg, sug.v[i].title);
		}
	} else if (*msg)
		put(y, 2, W - 4, msgerr ? Error : Dim, msg);
	else if (visual >= 0)
		put(y, 2, W - 4, Dim, "visual");
	if (!prompting && (*pend || count)) {
		snprintf(s, sizeof s, "%.*d%s", count ? 1 : 0, count, pend);
		putr(y, W - 2, Dim, s);
	}
	flush();
}

/* ---- input ---- */

static void
endprompt(void)
{
	prompting = 0;
	listfree(&sug);
	sugsel = -1;
}

static void
complete(void)
{
	if (starts(input, "addto ")) {
		glob_t g;
		char *pat = datafile("playlists/*.tsv");
		if (!glob(pat, 0, NULL, &g)) {
			for (size_t i = 0; i < g.gl_pathc; i++) {
				char *n = strrchr(g.gl_pathv[i], '/') + 1;
				if (starts(n, input + 6)) {
					snprintf(input + 6, sizeof input - 6, "%.*s", (int)strlen(n) - 4, n);
					break;
				}
			}
			globfree(&g);
		}
		free(pat);
	} else if (*input && !strchr(input, ' '))
		for (size_t i = 0; i < LEN(cmds); i++)
			if (starts(cmds[i].name, input)) {
				snprintf(input, sizeof input, "%s ", cmds[i].name);
				break;
			}
}

static void
promptkey(const char *k)
{
	size_t n = strlen(input), min = 0;
	int issearch = prompting == ':' && starts(input, "search ");
	if (issearch)
		min = 7;                 /* the label, not editable */
	if (prompting == 'y') {
		prompting = 0;
		*msg = 0;
		if (!strcmp(k, "y"))
			confirmed();
		return;
	}
	if (!strcmp(k, "<esc>") || !strcmp(k, "<c-c>") || (!strcmp(k, "<bs>") && n <= min)) {
		if (prompting == '/')
			top()->sel = findorig;
		endprompt();
		return;
	}
	if (!strcmp(k, "<cr>")) {
		char line[sizeof input];
		int p = prompting;
		strcpy(line, input);
		endprompt();
		if (p == '/') {
			more(top());
			return;
		}
		count = 0;
		n = strlen(line);
		while (n && line[n - 1] == ' ' && !issearch)
			line[--n] = 0;
		if (!issearch || line[7])
			run(line);
		return;
	}
	if (issearch && sug.n && (!strcmp(k, "<down>") || !strcmp(k, "<up>") || !strcmp(k, "<tab>") ||
	    !strcmp(k, "<c-n>") || !strcmp(k, "<c-p>"))) {
		int d = !strcmp(k, "<up>") || !strcmp(k, "<c-p>") ? -1 : 1;
		sugsel = sugsel < 0 && d < 0 ? sug.n - 1 : (sugsel + d + sug.n) % sug.n;
		snprintf(input + 7, sizeof input - 7, "%s", sug.v[sugsel].title);
		return;
	}
	if (!strcmp(k, "<tab>")) {
		complete();
		return;
	}
	if (!strcmp(k, "<bs>")) {
		do n--; while (n > min && (input[n] & 0xc0) == 0x80);
		input[n] = 0;
	} else if (!strcmp(k, "<c-u>"))
		input[min] = 0;
	else if (!strcmp(k, "<c-w>")) {
		while (n > min && input[n - 1] == ' ') n--;
		while (n > min && input[n - 1] != ' ') n--;
		input[n] = 0;
	} else {
		if (!strcmp(k, "<space>"))
			k = " ";
		else if (!strcmp(k, "<lt>"))
			k = "<";
		else if (*k == '<')
			return;
		if (n + strlen(k) < sizeof input)
			strcat(input, k);
	}
	if (prompting == '/') {
		snprintf(findstr, sizeof findstr, "%.255s", input);
		top()->sel = findorig;
		findfrom(findorig, 1);
	} else
		suggest();
}

static void
key(const char *k)
{
	int prefix = 0;
	if (prompting) {
		promptkey(k);
		return;
	}
	if (!strcmp(k, "<lt>"))
		k = "<";
	*msg = 0;
	if (!*pend && isdigit((unsigned char)*k) && (*k != '0' || count)) {
		count = MIN(count * 10 + *k - '0', 99999);
		return;
	}
	if (!strcmp(k, "<esc>") || !strcmp(k, "<c-c>")) {
		*pend = count = 0;
		visual = -1;
		return;
	}
	if (strlen(pend) + strlen(k) >= sizeof pend)
		*pend = 0;
	strcat(pend, k);
	for (size_t i = 0; i < LEN(keys); i++) {
		/* a selection needs no second d or y */
		if (!strcmp(keys[i].seq, pend) || (visual >= 0 && !pend[1] &&
		    keys[i].seq[0] == *pend && keys[i].seq[1] == *pend && !keys[i].seq[2])) {
			*pend = 0;
			run(keys[i].cmd);
			count = 0;
			return;
		}
		prefix |= starts(keys[i].seq, pend);
	}
	if (!prefix)
		*pend = count = 0;
}

static void
wheel(int d)
{
	View *v = top();
	int h = listh();
	if (tab == Lyrics) {
		lyoff += d;
		return;
	}
	if (!v || !v->l.n)
		return;
	v->top = CLAMP(v->top + d, 0, MAX(v->l.n - h, 0));
	v->sel = CLAMP(v->sel, v->top, MIN(v->top + h, v->l.n) - 1);
	while (d < 0 && v->sel > v->top && v->l.v[v->sel].kind == Head)
		v->sel--;
	fixsel(v);
	more(v);
}

/* b: button and flags as sent by the terminal; x, y from 0 */
static void
mouseevent(int b, int x, int y, int down)
{
	static long last;
	static int lastrow = -1, bar;
	int motion = b & 32, btn = b & 3;
	Zone *z = NULL;
	View *v = top();

	if (b & 64) {
		if (!prompting && down && btn < 2) {
			if (y >= H - 5)
				run(btn ? "vol -5" : "vol +5");
			else
				wheel(btn ? 3 : -3);
		}
		return;
	}
	/* later zones are drawn on top */
	for (int i = 0; i < nzones; i++)
		if (y == zones[i].y && x >= zones[i].x && x < zones[i].x + zones[i].w)
			z = &zones[i];
	if (bar) {                       /* follow the drag, seek on release */
		for (int i = 0; i < nzones; i++)
			if (zones[i].kind == ZBar)
				dragpos = zones[i].arg * CLAMP((x - zones[i].x + 0.5) / zones[i].w, 0, 1);
		if (!down) {
			char s[32];
			snprintf(s, sizeof s, "seek %.1f", MAX(dragpos, 0));
			bar = 0;
			dragpos = -1;
			run(s);
		}
		return;
	}
	if (!down) {
		pressrow = -1;
		return;
	}
	if (motion) {                    /* drag over rows: select them */
		if (pressrow >= 0 && z && z->kind == ZRow && v && pressrow < v->l.n && z->arg != v->sel) {
			if (visual < 0)
				visual = pressrow;
			v->sel = z->arg;
		}
		return;
	}
	*pend = count = 0;
	if (prompting) {
		if (prompting == ':' && z && z->kind == ZSug && btn == 0 && z->arg < sug.n) {
			char *q = sdup(sug.v[z->arg].title);
			endprompt();
			search(q);
			free(q);
		}
		return;
	}
	*msg = 0;
	if (btn == 2) {
		c_back("");
		return;
	}
	if (btn != 0 || !z)
		return;
	switch (z->kind) {
	case ZCmd: run(z->cmd); break;
	case ZFilter: setfilter(z->arg); break;
	case ZNext: play(z->arg, 0); break;
	case ZBar:
		bar = 1;
		dragpos = z->arg * (x - z->x + 0.5) / z->w;
		break;
	case ZRow:
		visual = -1;
		if (lastrow == z->arg && v->sel == z->arg &&
		    ms() - last < 400) {
			lastrow = -1;
			c_open("");
			break;
		}
		v->sel = pressrow = lastrow = z->arg;
		last = ms();
		break;
	}
}

static void
readkeys(void)
{
	static const struct { const char *seq, *name; } esc[] = {
		{ "[A", "<up>" }, { "[B", "<down>" }, { "[C", "<right>" }, { "[D", "<left>" },
		{ "OA", "<up>" }, { "OB", "<down>" }, { "OC", "<right>" }, { "OD", "<left>" },
		{ "[H", "<home>" }, { "[F", "<end>" }, { "OH", "<home>" }, { "OF", "<end>" },
		{ "[1~", "<home>" }, { "[4~", "<end>" }, { "[5~", "<pgup>" }, { "[6~", "<pgdn>" },
	};
	static char b[4096];
	static size_t held;              /* a mouse report cut short by the last read */
	char k[16];
	ssize_t n = read(0, b + held, sizeof b - 1 - held);
	if (n <= 0) {
		if (n == 0 || (errno != EINTR && errno != EAGAIN))
			running = 0;
		return;
	}
	n += held;
	held = 0;
	b[n] = 0;
	/* a lone escape may be the start of a sequence still on its way */
	while ((b[n - 1] == 27 || (n > 1 && b[n - 1] == '[' && b[n - 2] == 27)) && n < (ssize_t)sizeof b - 1) {
		struct pollfd fd = { 0, POLLIN, 0 };
		ssize_t m = poll(&fd, 1, 25) > 0 ? read(0, b + n, sizeof b - 1 - n) : 0;
		if (m <= 0)
			break;
		b[n += m] = 0;
	}
	for (ssize_t i = 0; i < n; ) {
		unsigned char c = b[i];
		size_t e;
		if (starts(b + i, "\033[<")) {
			int mb, mx, my;
			e = i + 3 + strspn(b + i + 3, "0123456789;");
			if ((ssize_t)e == n && n - i < 32) {
				memmove(b, b + i, held = n - i);
				return;
			}
			if (sscanf(b + i + 3, "%d;%d;%d", &mb, &mx, &my) == 3 && (b[e] == 'M' || b[e] == 'm')) {
				mouseevent(mb, mx - 1, my - 1, b[e] == 'M');
				if (running)
					draw();  /* the next click needs fresh zones */
			}
			i = MIN((ssize_t)e + 1, n);
			continue;
		}
		if (c == 27 && i + 1 < n) {
			for (e = 0; e < LEN(esc) && !starts(b + i + 1, esc[e].seq); e++);
			if (e < LEN(esc)) {
				key(esc[e].name);
				i += 1 + strlen(esc[e].seq);
			} else if (b[i + 1] == '[') {    /* unknown sequence: skip it */
				for (i += 2; i < n && (b[i] < '@' || b[i] > '~'); i++);
				i++;
			} else {
				key("<esc>");
				i++;
			}
			continue;
		}
		if (c == 27) strcpy(k, "<esc>");
		else if (c == '\r' || c == '\n') strcpy(k, "<cr>");
		else if (c == '\t') strcpy(k, "<tab>");
		else if (c == 127 || c == 8) strcpy(k, "<bs>");
		else if (c == ' ') strcpy(k, "<space>");
		else if (c == '<') strcpy(k, "<lt>");
		else if (c < 27) snprintf(k, sizeof k, "<c-%c>", c + 'a' - 1);
		else {
			int l = 1;
			while (i + l < n && (b[i + l] & 0xc0) == 0x80 && l < 6)
				l++;
			snprintf(k, sizeof k, "%.*s", l, b + i);
			i += l - 1;
		}
		i++;
		key(k);
	}
}

static void
readfifo(void)
{
	char b[1024];
	ssize_t n = read(fifofd, b, sizeof b - 1);
	if (n <= 0)
		return;
	b[n] = 0;
	for (char *s = b, *l; (l = strsep(&s, "\n")); )
		if (*l) {
			count = 0;
			run(l);
		}
}

/* ---- setup ---- */

static void
restore(void)
{
	if (rawmode) {
		setmouse(0);
		fputs("\033[0m\033[?25h\033[?1049l", stdout);
		fflush(stdout);
		tcsetattr(0, TCSAFLUSH, &origtio);
		rawmode = 0;
	}
}

static void
die(const char *f, ...)
{
	va_list ap;
	restore();
	fputs("hum: ", stderr);
	va_start(ap, f);
	vfprintf(stderr, f, ap);
	va_end(ap);
	putc('\n', stderr);
	exit(1);
}

static void
onsignal(int s)
{
	Job *none = NULL;
	int e = errno;
	if (s == SIGWINCH || s == SIGCONT)
		resized = 1;
	else
		quitsig = 1;
	(void)!write(wake[1], &none, sizeof none);
	errno = e;
}

static void
resize(void)
{
	struct winsize ws;
	resized = 0;
	if (ioctl(1, TIOCGWINSZ, &ws) || !ws.ws_col || !ws.ws_row)
		ws.ws_col = 80, ws.ws_row = 24;
	W = ws.ws_col;
	H = ws.ws_row;
	scr = ck(realloc(scr, W * H * sizeof *scr));
	old = ck(realloc(old, W * H * sizeof *old));
	memset(old, 0, W * H * sizeof *old);
	fputs("\033[0m\033[2J", stdout);
}

static void
savestate(void)
{
	char *p = datafile("queue.tsv");
	FILE *f;
	savelist(p, &Q);
	free(p);
	p = datafile("state");
	if ((f = fopen(p, "w"))) {
		fprintf(f, "%d %.1f %d %d %d %d %d\n", gone ? -1 : cur, pos, volume, autoplay, repeat, side, mouse);
		fclose(f);
	}
	free(p);
}

static void
loadstate(void)
{
	char *p = datafile("queue.tsv");
	FILE *f;
	int c = -1;
	double at = 0;
	Q = loadlist(p);
	free(p);
	p = datafile("state");
	if ((f = fopen(p, "r"))) {
		if (fscanf(f, "%d %lf %d %d %d %d %d", &c, &at, &volume, &autoplay, &repeat, &side, &mouse) < 6)
			c = -1;
		repeat = CLAMP(repeat, 0, RepOne);
		side = CLAMP(side, 0, SideLast - 1);
		fclose(f);
	}
	free(p);
	if (c >= 0 && c < Q.n) {         /* ready where you left off, paused */
		setnow(c);
		paused = 1;
		startpos = pos = at;
		queue()->sel = c;
	}
	p = datafile("favourites.tsv");
	fav = loadlist(p);
	free(p);
}

static void
usage(void)
{
	fputs("usage: hum [-o mpv-option=value] [search words | link]\n"
	      "       hum -c command     send a command to the running hum\n"
	      "       hum -s             print what is playing\n"
	      "       hum -v\n", stderr);
	exit(1);
}

int
main(int argc, char *argv[])
{
	char *opt[16], *remote = NULL, *p, *words = NULL;
	int c, nopt = 0, show = 0, lock, saved = 0;

	while ((c = getopt(argc, argv, "o:c:svh")) != -1)
		switch (c) {
		case 'o': if (nopt < (int)LEN(opt)) opt[nopt++] = optarg; break;
		case 'c': remote = optarg; break;
		case 's': show = 1; break;
		case 'v': puts("hum " VERSION); return 0;
		default: usage();
		}
	if (!setlocale(LC_CTYPE, "") || MB_CUR_MAX == 1)
		if (!setlocale(LC_CTYPE, "C.UTF-8"))
			setlocale(LC_CTYPE, "en_US.UTF-8");

	p = getenv("XDG_DATA_HOME");
	datadir = p && *p ? fmt("%s/hum", p) : fmt("%s/.local/share/hum", S(getenv("HOME")));
	p = getenv("XDG_CACHE_HOME");
	cachedir = p && *p ? fmt("%s/hum", p) : fmt("%s/.cache/hum", S(getenv("HOME")));
	p = getenv("XDG_RUNTIME_DIR");
	rundir = p && *p ? fmt("%s/hum", p) : fmt("%s/run", datadir);
	mkdirs(rundir);
	mkdirs(cachedir);
	p = datafile("playlists");
	mkdirs(p);
	free(p);

	char *fifo = fmt("%s/fifo", rundir);
	if (show) {
		char b[1024];
		p = fmt("%s/now", rundir);
		FILE *f = fopen(p, "r");
		if (!f || !fgets(b, sizeof b, f))
			return 1;
		fputs(b, stdout);
		return 0;
	}
	if (remote) {
		int fd = open(fifo, O_WRONLY | O_NONBLOCK);
		if (fd < 0)
			die("not running");
		dprintf(fd, "%s\n", remote);
		return 0;
	}
	if (!isatty(0) || !isatty(1))
		die("needs a terminal");
	p = fmt("%s/lock", rundir);
	lock = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB))
		die("already running; hum -c sends it commands");
	free(p);
	unlink(fifo);
	if (!mkfifo(fifo, 0600))
		fifofd = open(fifo, O_RDWR | O_NONBLOCK | O_CLOEXEC);

	if (pipe(wake))
		die("pipe: %s", strerror(errno));
	for (int i = 0; i < 2; i++)
		fcntl(wake[i], F_SETFD, FD_CLOEXEC);
	fcntl(wake[0], F_SETFL, O_NONBLOCK);
	curl_global_init(CURL_GLOBAL_DEFAULT);
	srandom(time(NULL) ^ getpid());

	pushview(Queue, sdup("Queue"));
	pushview(Library, sdup("Library"));
	View *home = pushview(Home, sdup("Home"));
	home->browse = sdup("FEmusic_home");
	explore(&home->l);
	fixsel(home);
	loadstate();
	loadlibrary();
	mpvinit(opt, nopt);
	setvol(volume);

	tcgetattr(0, &origtio);
	struct termios t = origtio;
	t.c_iflag &= ~(IXON | ICRNL | BRKINT | ISTRIP);
	t.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN);
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	tcsetattr(0, TCSAFLUSH, &t);
	rawmode = 1;
	fputs("\033[?1049h\033[?25l", stdout);
	setmouse(mouse);
	struct sigaction sa = { .sa_handler = onsignal, .sa_flags = SA_RESTART };
	sigaction(SIGWINCH, &sa, NULL);
	sigaction(SIGCONT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	loadpage(home);
	for (; optind < argc; optind++) {
		cat(&words, words ? " " : "");
		cat(&words, argv[optind]);
	}
	if (words)
		c_search(words);
	needlyrics();

	while (running && !quitsig) {
		View *v = top();
		int busy = (v && v->loading) || (hasnow && !paused && (!loaded || buffering));
		int wait = busy ? 100 : hasnow && !paused ? 250 : sleepat ? 1000 : -1;
		struct pollfd fd[] = { { 0, POLLIN, 0 }, { wake[0], POLLIN, 0 }, { fifofd, POLLIN, 0 } };
		if (resized)
			resize();
		status();
		draw();
		if (poll(fd, 3, wait) < 0 && errno != EINTR)
			break;
		spin = busy ? spin + 1 : 0;
		if (fd[0].revents)
			readkeys();
		if (fd[1].revents) {
			Job *j;
			while (read(wake[0], &j, sizeof j) == sizeof j)
				if (j)
					finish(j);
			if (sugdirty && !sugbusy && prompting == ':')
				suggest();
		}
		mpvevents();
		if (loadat && ms() >= loadat) {
			lastlook = 0;
			load(0);
		}
		prefetch();
		if (fd[2].revents)
			readfifo();
		if (sleepat && time(NULL) >= sleepat) {
			sleepat = 0;
			setpause(1);
			say(0, "good night");
		}
		if (time(NULL) / 60 != saved) {  /* survive a crash or a pulled plug */
			saved = time(NULL) / 60;
			savestate();
		}
	}
	savestate();
	restore();
	hasnow = 0;
	status();
	unlink(fifo);
	mpv_terminate_destroy(mpv);
	return 0;
}
