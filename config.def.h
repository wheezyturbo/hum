/* hum: copy to config.h, edit, recompile. */

/* colours are SGR parameters. The background is always your terminal's own.
 * To follow the terminal palette (pywal etc.) use e.g. "32" for Accent,
 * "90" for Dim and "100" for selbg. */
static const char *style[] = {
	[Norm]   = "0",
	[Bold]   = "1",
	[Dim]    = "38;5;246",
	[Faint]  = "38;5;240",
	[Heading]= "1;38;5;246",
	[Accent] = "38;2;143;201;158",
	[AccentB]= "1;38;2;143;201;158",
	[Error]  = "38;2;224;122;108",
};
static const char *selbg = "48;5;236";   /* cursor line */
static const char *visbg = "48;5;238";   /* visual selection */

static const int  sidewidth   = 38;      /* right pane; hidden below sidemin columns */
static const int  sidemin     = 104;
static const int  relnum      = 0;       /* 1: relative line numbers */
static const int  histmax     = 500;     /* history entries shown */

/* start-up defaults; volume, autoplay and repeat are remembered after that */
static int volume   = 80;
static int autoplay = 1;                 /* keep going with radio when the queue ends */
static int side     = SideQueue;         /* SideOff, SideQueue, SideLyrics */

static const char *ytdlp   = "yt-dlp";
static const char *format  = "bestaudio/best";
static const char *musicdir = "~/Music/hum";   /* where :w puts files */
#define CACHEMB 1024                     /* MB of heard songs kept in ~/.cache/hum; 0: none */
static const char *country = "";         /* "IN", "US"...; empty: from your IP */

/* run on every new track with title, artist and album appended; e.g.
 * { "notify-send", "-a", "hum", NULL } */
static const char *notify[] = { NULL };

/* any mpv option */
static const char *mpvopts[][2] = {
	{ "vid", "no" },
	{ "audio-client-name", "hum" },
	{ "cache", "yes" },
	{ "demuxer-max-bytes", "64MiB" },
	/* { "af", "loudnorm=I=-16" }, */
};

/* Every key runs a command, the same ones ':' and `hum -c` take.
 * Specials: <cr> <esc> <space> <tab> <bs> <up> <down> <left> <right>
 * <pgup> <pgdn> <home> <end> <c-a>..<c-z>. Sequences work; counts too. */
static const Key keys[] = {
	{ "j",       "down" },        { "<down>",  "down" },
	{ "k",       "up" },          { "<up>",    "up" },
	{ "gg",      "top" },         { "<home>",  "top" },
	{ "G",       "bottom" },      { "<end>",   "bottom" },
	{ "<c-d>",   "scroll 0.5" },  { "<c-u>",   "scroll -0.5" },
	{ "<c-f>",   "scroll 1" },    { "<c-b>",   "scroll -1" },
	{ "<pgdn>",  "scroll 1" },    { "<pgup>",  "scroll -1" },
	{ "zz",      "center" },
	{ "l",       "open" },        { "<cr>",    "open" },
	{ "<right>", "open" },
	{ "h",       "back" },        { "<bs>",    "back" },
	{ "<left>",  "back" },        { "<c-o>",   "back" },
	{ "L",       "tabnext" },     { "gt",      "tabnext" },
	{ "H",       "tabprev" },     { "gT",      "tabprev" },
	{ "gh",      "tab home" },    { "gs",      "tab search" },
	{ "gq",      "tab queue" },   { "gl",      "tab library" },
	{ "gy",      "tab lyrics" },
	{ "gp",      "playing" },
	{ "ga",      "artist" },      { "gb",      "album" },
	{ "s",       "prompt search " },
	{ ":",       "prompt" },
	{ "/",       "find" },
	{ "n",       "findnext" },    { "N",       "findprev" },
	{ "<tab>",   "filter" },
	{ "v",       "visual" },      { "V",       "visual" },
	{ "a",       "append" },      { "A",       "playnext" },
	{ "dd",      "delete" },      { "x",       "delete" },
	{ "yy",      "yank" },        { "p",       "paste" },
	{ "J",       "shift 1" },     { "K",       "shift -1" },
	{ "u",       "undo" },
	{ "f",       "fav" },
	{ "P",       "prompt addto " },
	{ "R",       "radio" },
	{ "W",       "w" },
	{ "<space>", "pause" },
	{ ">",       "next" },        { "<",       "prev" },
	{ "]",       "seek +5" },     { "[",       "seek -5" },
	{ "}",       "seek +30" },    { "{",       "seek -30" },
	{ "+",       "vol +5" },      { "=",       "vol +5" },
	{ "-",       "vol -5" },      { "m",       "mute" },
	{ "S",       "shuffle" },     { "r",       "repeat" },
	{ "t",       "side" },
	{ "<c-l>",   "redraw" },
	{ "?",       "help" },
	{ "ZZ",      "q" },           { "q",       "q" },
};
