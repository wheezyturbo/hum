# Changelog

## 0.2.0 (2026-12-30)

- Mouse: click, double click, right click, drag and wheel. `:mouse` turns it off, and hum remembers that
- When YouTube asks for a bot check, hum says so and stops instead of trying more songs
- Songs you have heard are kept in `~/.cache/hum` (up to 1 GB, `CACHEMB` in config.h) and play again without asking YouTube
- When the quick lookup meets a bot check, hum tries one full yt-dlp lookup, so token plugins work
- Far fewer requests to YouTube: a song takes one instead of about six, the next song is looked up shortly before its turn rather than at once, skipping quickly only looks up the song you stop at, and links are reused for five hours

## 0.1.0 (2026-12-29)

First release.

- Search with suggestions, home, charts, moods, artist, album and playlist pages, without an account
- Queue with visual mode, cut, copy, paste, move and undo
- Radio when the queue ends, shuffle, repeat, sleep timer, playback speed
- Synced lyrics
- Favourites, playlists and history as tab separated text
- Downloads, played from disk afterwards
- `hum -c` and `hum -s` for media keys, scripts and status bars
