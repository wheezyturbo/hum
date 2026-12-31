# hum

[![ci](https://github.com/wheezyturbo/hum/actions/workflows/ci.yml/badge.svg)](https://github.com/wheezyturbo/hum/actions/workflows/ci.yml)

YouTube Music in a terminal. No account, no ads, vim keys. C, libmpv, libcurl
and yt-dlp; no curses, no daemon, no config parser.

![An album in hum, with what plays next on the right](docs/album.png)

![Lyrics that follow the song](docs/lyrics.png)

## Install

    # Arch            pacman -S mpv curl yt-dlp ffmpeg
    # Debian/Ubuntu   apt install libmpv-dev libcurl4-openssl-dev pkg-config ffmpeg
    # macOS           brew install mpv curl yt-dlp pkg-config ffmpeg
    # and there:      export PKG_CONFIG_PATH=$(brew --prefix libarchive)/lib/pkgconfig
    make && sudo make install

Get yt-dlp from its own releases or `pipx install 'yt-dlp[default]'` if your
distribution's copy is old: YouTube breaks old versions. Current versions also
want a JavaScript runtime such as deno. ffmpeg is only needed for downloads.

## Use

    hum                       start where you left off
    hum burial archangel      start with a search
    hum 'https://music.youtube.com/playlist?list=...'

`?` lists every key. The ones to start with:

| key | |
|---|---|
| `s` | search, with suggestions; `tab` switches songs, albums, artists... |
| `j k gg G ^d ^u 5j` | move |
| `l` or enter, `h` | open or play, back |
| `H L`, `gh gs gq gl gy` | tabs: home, search, queue, library, lyrics |
| `/ n N` | find in the list |
| `space < > [ ] - +` | pause, previous, next, seek, volume |
| `a A` | add to the queue, play next (also whole albums and playlists) |
| `v`, `dd yy p`, `J K`, `u` | select, cut, copy, paste, move, undo |
| `f`, `P` | favourite, add to a playlist |
| `R`, `S`, `r` | radio from this song, shuffle what's next, repeat |
| `ga gb` | go to the artist, the album |
| `t` | side pane: up next, synced lyrics, off |
| `W` | download; downloaded songs play from disk |
| `:` | any command: `:vol 40`, `:seek 1:30`, `:sleep 30`, `:save mix`, `:speed 1.2` |

The mouse works too: click tabs and what's up next, double click to play or
open, right click to go back, drag over songs to select them, drag the progress
bar to seek, and scroll over the player for volume. Hold shift to select text
as usual, or turn the mouse off with `:mouse`.

Enter in an album or playlist queues all of it. Enter anywhere else plays the
song and continues with radio (`:autoplay` turns that off).

## Script it

Keys, `:` and the shell share one set of commands:

    hum -c pause              bind this to your media keys
    hum -c 'vol +5'
    hum -s                    "▶ Title - Artist", for a status bar

Songs live in `~/.local/share/hum` as tab separated text, one per line, so
grep, sort, cat and git all work on favourites, history and playlists.

## Configure

Edit `config.h` and run `make`. Keys, colours, layout, audio format, download
folder, notifications and mpv options are all there.

## When YouTube asks for a bot check

"Sign in to confirm you're not a bot" means YouTube distrusts your network, not
that hum needs an account. hum keeps its requests few: one for each new song,
none for songs it has kept. If YouTube still asks:

1. Update yt-dlp and install [deno](https://deno.com), which it uses to run
   YouTube's scripts.
2. Turn off a VPN, or try another network. A flagged address often recovers by
   itself after some hours or days.
3. Add a token provider plugin such as
   [bgutil](https://github.com/Brainicism/bgutil-ytdlp-pot-provider), as
   yt-dlp's [PO token guide](https://github.com/yt-dlp/yt-dlp/wiki/PO-Token-Guide)
   describes. When its own quick lookup is refused, hum asks yt-dlp for a full
   one, which uses the plugin. A token doesn't lift a block on your address.

`yt-dlp -F 'https://www.youtube.com/watch?v=...'` shows whether it worked. hum
runs yt-dlp with your own `~/.config/yt-dlp/config`, so options set there count.

## Limits

It reads the same private API as the YouTube Music website, so a change there
can break it. Without an account there is no personal library or
recommendations, and songs that need sign-in or Premium don't play.

## Help out

See [CONTRIBUTING.md](CONTRIBUTING.md). `make check` runs the tests offline.
hum is [MIT licensed](LICENSE) and not affiliated with YouTube or Google.
