#!/bin/sh
# Drives hum in a real terminal (tmux) against tests/server.py.
# usage: tests/run.sh        needs tmux and python3
cd "$(dirname "$0")" || exit 1

HUM_TMP=$PWD/tmp
sock=hum-test-$$
rm -rf "$HUM_TMP"
mkdir -p "$HUM_TMP/data/hum/playlists" "$HUM_TMP/home"
rt=$(mktemp -d)
export HUM_TMP XDG_DATA_HOME="$HUM_TMP/data" XDG_RUNTIME_DIR="$rt" XDG_CACHE_HOME="$HUM_TMP/cache" HOME="$HUM_TMP/home"
export PATH="$PWD/bin:$PATH" LC_ALL="${HUM_LOCALE:-C.UTF-8}" no_proxy=127.0.0.1 NO_PROXY=127.0.0.1
export ASAN_OPTIONS=detect_leaks=0
fails=0 n=0

python3 server.py & server=$!
trap 'exit 1' HUP INT TERM PIPE
trap 'tmux -L "$sock" kill-server 2>/dev/null; kill $server 2>/dev/null; rm -rf "$rt"' EXIT

screen() { tmux -L "$sock" capture-pane -p -t hum; }
keys()   { tmux -L "$sock" send-keys -t hum "$@"; }
c()      { for x in "$@"; do ./hum -c "$x"; done; sleep 0.1; }
now()    { cat "$rt/hum/now" 2>/dev/null; }
q()      { c "save! q"; cut -f2 "$XDG_DATA_HOME/hum/playlists/q.tsv" | tr '\n' ',' ; }
shows()  { screen | grep -q -- "$1"; }
plays()  { [ "$(now)" = "▶ $1" ]; }
queued() { [ "$(q)" = "$1" ]; }

# t description command...   passes as soon as the command does, within 10 s
t() {
	what=$1 i=0
	shift
	n=$((n + 1))
	until "$@" 2>/dev/null; do
		i=$((i + 1))
		if [ $i -ge 50 ]; then
			echo "FAIL $what"
			screen
			now
			tail -4 "$HUM_TMP/ytdlp.log"
			fails=$((fails + 1))
			return
		fi
		sleep 0.2
	done
	echo "ok   $what"
}
looked()  { grep -c -- "watch?v=$1" "$HUM_TMP/ytdlp.log"; }
once()    { [ "$(looked "$1")" = "$2" ]; }     # song or prefix, times looked up
launch() {
	tmux -L "$sock" -f /dev/null new-session -d -s hum -x 130 -y 36 \
		"./hum -o ao=null 2>'$HUM_TMP/err'; echo exit \$? >>'$HUM_TMP/err'; sleep 600"
	tmux -L "$sock" set -g status off
}
exited() { grep -q '^exit 0$' "$HUM_TMP/err"; }
clean()  { ! grep -E 'runtime error|Sanitizer' "$HUM_TMP/err"; }

for i in 1 2 3 4 5; do
	printf 'five%07d\tSong %d\tArtist %d\tAlbum\t4:00\n' $i $i $i
done > "$XDG_DATA_HOME/hum/playlists/five.tsv"

for i in 1 2 3 4 5 6 7; do
	printf 'fresh%06d\tFresh %d\tArtist\tAlbum\t4:00\n' $i $i
done > "$XDG_DATA_HOME/hum/playlists/alt.tsv"

printf 'old00000001\tOld 1\tArtist\tAlbum\t4:00\nold00000002\tOld 2\tArtist\tAlbum\t4:00\n' \
	> "$XDG_DATA_HOME/hum/playlists/again.tsv"

launch
t "home loads" shows "Someone & Co"
t "control characters are dropped" shows "Fresh \[31mpicks"

keys s; keys -l "fin"
t "suggestions while typing" shows "fin live"
keys Enter
t "search results" shows "Find 3 .*Someone & Co .*3:03"
c bottom
t "longer results load on demand" shows "Find 24"
c "tab home" bottom album
c open
t "album page" shows "Track 12 .*Someone & Co .*2:12"
t "album header" shows "Debut .*Someone & Co · Album · 1999 · 12 songs"
c append
t "one song queued starts playing" plays "Track 1 - Someone & Co"
t "radio follows the last song" shows "Radio 5"
c "tab lyrics" "seek 0:31"
t "lyrics follow the song" shows "line at 30"

c autoplay "tab library" bottom open
t "playlist opens" shows "Song 5"
c 3 open
t "enter plays from the cursor" plays "Song 3 - Artist 3"
t "and queues the whole list" queued "Song 1,Song 2,Song 3,Song 4,Song 5,"
sleep 4
t "but only this song is looked up" once five 1
c "seek 3:35"
t "the next one is, shortly before its turn" grep -q -- "--print.*five0000004" "$HUM_TMP/ytdlp.log"
sleep 0.5
c next
t "next" plays "Song 4 - Artist 4"
c pause
t "pause" sh -c "grep -q ‖ '$rt/hum/now'"
c pause prev
t "previous" plays "Song 3 - Artist 3"
t "links are reused" once five0000003 1

c "tab queue" 5 delete
t "delete" queued "Song 1,Song 2,Song 3,Song 4,"
c top paste
t "paste" queued "Song 1,Song 5,Song 2,Song 3,Song 4,"
c undo
t "undo" queued "Song 1,Song 2,Song 3,Song 4,"
c undo
t "redo" queued "Song 1,Song 5,Song 2,Song 3,Song 4,"
c top "shift 1"
t "move" queued "Song 5,Song 1,Song 2,Song 3,Song 4,"
keys g g v j d
t "visual delete" queued "Song 2,Song 3,Song 4,"
keys u
t "undo by key" queued "Song 5,Song 1,Song 2,Song 3,Song 4,"
c playing delete
t "a removed song plays on" plays "Song 3 - Artist 3"
c next
t "then comes the one after it" plays "Song 4 - Artist 4"
c "seek 3:59"
t "the queue ends" sh -c "[ ! -s '$rt/hum/now' ]"

c repeat bottom open
t "last song" plays "Song 4 - Artist 4"
c "seek 3:59"
t "repeat wraps around" plays "Song 5 - Artist 5"
c repeat repeat "vol 35"
t "volume" shows "vol 35"
c fav
t "favourites are saved" grep -q "Song" "$XDG_DATA_HOME/hum/favourites.tsv"
c w
t "download" sh -c "ls '$HOME/Music/hum' | grep -q 'five.*opus'"
rm -rf "$HOME/Music"

c "tab library" back
keys /; keys -l alt; keys Enter; keys Enter
t "find and open" shows "7 Fresh 7"
touch "$HUM_TMP/expired"
c 1 open
t "first song" plays "Fresh 1 - Artist"
c "seek 3:35"
t "looked up ahead" once fresh000002 1
c next
t "an expired link is fetched again" plays "Fresh 2 - Artist"
rm "$HUM_TMP/expired"
sleep 1
c next next next
t "skipping lands on the last song" plays "Fresh 5 - Artist"
t "without looking up the ones between" once fresh000004 0
sleep 1
touch "$HUM_TMP/noquick"
c 6 open
t "the full lookup steps in when the quick one finds nothing" plays "Fresh 6 - Artist"
rm "$HUM_TMP/noquick"
sleep 1
touch "$HUM_TMP/quickbot"
c "tab library" back
keys /; keys -l again; keys Enter; keys Enter
t "find the old list" shows "2 Old 2"
c 1 open
t "the full lookup answers a bot check" plays "Old 1 - Artist"
t "with two calls" once old00000001 2
t "a heard song is kept" [ -s "$XDG_CACHE_HOME/hum/old00000001.mka" ]
c next
t "and goes first from then on" plays "Old 2 - Artist"
t "with one call" once old00000002 1
rm "$HUM_TMP/quickbot"
c "seek 0" prev
t "a kept song plays" plays "Old 1 - Artist"
t "without asking again" once old00000001 2
echo junk > "$XDG_CACHE_HOME/hum/old00000002.mka"
c next
t "a damaged copy is replaced" plays "Old 2 - Artist"
t "with a whole one" sh -c "[ \$(wc -c < '$XDG_CACHE_HOME/hum/old00000002.mka') -gt 100000 ]"
sleep 1
c "tab library" back
keys /; keys -l alt; keys Enter; keys Enter
t "back to the long list" shows "7 Fresh 7"
c 6 open
t "and playing it" plays "Fresh 6 - Artist"
sleep 1
touch "$HUM_TMP/unavailable"
c next
t "yt-dlp's errors are shown" shows "Video unavailable"
rm "$HUM_TMP/unavailable"
sleep 1
touch "$HUM_TMP/bot"
c "tab queue" 4 open
t "a bot check is explained" shows "wants a bot check"
before=$(wc -l < "$HUM_TMP/ytdlp.log")
sleep 2
t "and hum stops asking" [ "$before" = "$(wc -l < "$HUM_TMP/ytdlp.log")" ]
rm "$HUM_TMP/bot"
sleep 1
c "tab library" 1 open
c "search refused"
t "refusals are explained" shows "refusing requests"
c nonsense
t "unknown command" shows "no command nonsense"
c help
t "help" shows "play or open"

# m button column row [M|m]: what a terminal sends for the mouse, from 1
m()     { keys -l "$(printf '\033[<%d;%d;%d%s' "$1" "$2" "$3" "${4:-M}")"; }
click() { m 0 "$1" "$2"; m 0 "$1" "$2" m; }
twice() { p=$(printf '\033[<0;%d;%dM\033[<0;%d;%dm' "$1" "$2" "$1" "$2"); keys -l "$p$p"; }
row()   { screen | grep -n -- "$1" | head -1 | cut -d: -f1; }
c "tab library" back "tab home"
click 35 1
t "click a tab" shows "^  Library"
y=$(row "five  ")
click 5 "$y"
t "click selects" shows "^▎ five"
sleep 0.5
twice 5 "$y"
t "double click opens" shows "3 Song 3"
sleep 0.5
twice 10 7
t "double click plays" plays "Song 3 - Artist 3"
click 70 34
t "click the bar to seek" shows " [12]:[0-9][0-9]  ━"
m 0 20 34; m 32 100 34; m 0 100 34 m
t "drag the bar" shows " 3:[0-9][0-9]  ━"
m 64 60 34
t "wheel over the player changes volume" shows "vol 40"
click 5 33
t "click the player to pause" sh -c "grep -q ‖ '$rt/hum/now'"
click 5 33
m 0 10 5; m 32 10 6; m 32 10 7; m 0 10 7 m
t "drag selects rows" shows "^visual\|^  visual"
m 2 10 7; m 2 10 7 m; m 2 10 7; m 2 10 7 m
t "right click goes back" shows "^  Library"
c "search fin"
t "results again" shows "Find 3 "
m 65 10 12; m 65 10 12; m 65 10 12
t "the wheel scrolls" shows "Find 24"
click 120 "$(row 'Song 4')"
t "click what is up next" plays "Song 4 - Artist 4"
c mouse
t "mouse off" shows "mouse off"
c mouse "tab queue"

tmux -L "$sock" resize-window -t hum -x 60 -y 20
t "small window" shows "vol 40"
tmux -L "$sock" resize-window -t hum -x 20 -y 8
t "tiny window" shows "bigger"
tmux -L "$sock" resize-window -t hum -x 130 -y 36
c "tab queue" top open
t "playing again" plays "Song 1 - Artist 1"
c "seek 1:00" q
t "quits cleanly" exited
t "no sanitizer reports" clean
tmux -L "$sock" kill-session -t hum
launch
t "comes back paused where it was" shows "‖ Song 1"
t "at the same position" shows "1:0[0-9]  ━"
t "one copy at a time" sh -c "tmux -L $sock new-window -d -t hum './hum 2>$HUM_TMP/second'; sleep 0.5; grep -q 'already running' '$HUM_TMP/second'"
c q
t "quits cleanly again" exited

echo "$((n - fails)) of $n passed"
[ $fails = 0 ]
