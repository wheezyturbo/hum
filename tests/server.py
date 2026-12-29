#!/usr/bin/env python3
"""Stand-in for YouTube Music's API and for the audio host. Everything it
serves is made up here, in the shape the real API uses."""
import io, json, math, struct, wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def tone(seconds=240, rate=8000):
    f = io.BytesIO()
    with wave.open(f, "wb") as w:
        w.setparams((1, 2, rate, 0, "NONE", ""))
        cycle = b"".join(struct.pack("<h", int(3000 * math.sin(i * math.pi / 20))) for i in range(40))
        w.writeframes(cycle * (seconds * rate // 40))
    return f.getvalue()


AUDIO = tone()


def text(*parts):
    return {"runs": [p if isinstance(p, dict) else {"text": p} for p in parts]}


def page(name, browse, kind):
    return {"text": name, "navigationEndpoint": {"browseEndpoint": {
        "browseId": browse, "browseEndpointContextSupportedConfigs": {
            "browseEndpointContextMusicConfig": {"pageType": "MUSIC_PAGE_TYPE_" + kind}}}}}


def row(vid, title, columns, dur=None):
    r = {"flexColumns": [{"musicResponsiveListItemFlexColumnRenderer": {"text": t}}
                         for t in [text(title)] + columns],
         "menu": {"musicResponsiveListItemRenderer": {"ignored": True}},
         "playlistItemData": {"videoId": vid}}
    if dur:
        r["fixedColumns"] = [{"musicResponsiveListItemFixedColumnRenderer": {"text": text(dur)}}]
    return {"musicResponsiveListItemRenderer": r}


def songs(prefix, first, n):
    return [row("%s%07d" % (prefix, i), "%s %d" % (prefix.title(), i),
                [text(page("Someone & Co", "UCsomeone", "ARTIST"), " • ",
                      page("Debut", "MPREb_debut", "ALBUM"), " • ", "3:%02d" % i), text("5M plays")])
            for i in range(first, first + n)]


def shelf(title, contents, cont=None):
    s = {"title": text(title), "contents": contents}
    if cont:
        s["continuations"] = [{"nextContinuationData": {"continuation": cont}}]
    return {"musicShelfRenderer": s}


def answer(ep, q):
    if ep == "search":
        if q.get("query") == "refused":
            return None
        if "continuation" in q:
            return {"continuationContents": shelf("", songs("find", 21, 5))}
        return {"contents": [shelf("Songs", songs("find", 1, 20), "more")]}
    if ep == "music/get_search_suggestions":
        return {"contents": [{"searchSuggestionsSectionRenderer": {"contents": [
            {"searchSuggestionRenderer": {"suggestion": text(q["input"], " live")}}]}}]}
    if ep == "next":
        n = [{"playlistPanelVideoRenderer": {
            "videoId": "radio%06d" % i, "title": text("Radio %d" % i), "lengthText": text("4:00"),
            "longBylineText": text(page("Station", "UCstation", "ARTIST"))}} for i in range(1, 6)]
        return {"contents": {"singleColumnMusicWatchNextResultsRenderer": {"tabbedRenderer": {
            "watchNextTabbedResultsRenderer": {"tabs": [
                {"tabRenderer": {"content": {"playlistPanelRenderer": {"contents": n}}}},
                {"tabRenderer": {"endpoint": {"browseEndpoint": {"browseId": "MPLYt_1"}}}}]}}}}}
    b = q.get("browseId", "")
    if b == "MPLYt_1":
        return {"contents": {"elementRenderer": {"newElement": {"type": {"componentType": {"model": {
            "timedLyricsModel": {"lyricsData": {"timedLyricsData": [
                {"lyricLine": "line at %d" % s, "cueRange": {"startTimeMilliseconds": str(s * 1000)}}
                for s in range(0, 240, 10)]}}}}}}}}}
    if b == "MPREb_debut":
        return {"secondaryContents": {"musicShelfRenderer": {"contents": [
                    row("album%06d" % i, "Track %d" % i, [text(), text("9 plays")], "2:%02d" % i)
                    for i in range(1, 13)]}},
                "tabs": [{"musicResponsiveHeaderRenderer": {
                    "title": text("Debut"), "subtitle": text("Album", " • ", "1999"),
                    "straplineTextOne": text(page("Someone & Co", "UCsomeone", "ARTIST")),
                    "secondSubtitle": text("12 songs")}}]}
    if b == "FEmusic_home":
        return {"contents": [{"musicCarouselShelfRenderer": {
            "header": {"musicCarouselShelfBasicHeaderRenderer": {"title": text("Fresh \u001b[31mpicks")}},
            "contents": [{"musicTwoRowItemRenderer": {
                "title": text("Debut"), "subtitle": text("Album", " • ", "Someone & Co"),
                "navigationEndpoint": {"browseEndpoint": {"browseId": "MPREb_debut"}}}}]}}]}
    return {}


class Handler(BaseHTTPRequestHandler):
    def send(self, code, kind, body):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def do_POST(self):
        q = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        a = answer(self.path.split("?")[0].strip("/"), q)
        self.send(403 if a is None else 200, "application/json", json.dumps(a or {}).encode())

    def do_GET(self):
        gone = "expired" in self.path
        self.send(404 if gone else 200, "audio/wav", b"" if gone else AUDIO)

    def log_message(self, *a):
        pass


ThreadingHTTPServer(("127.0.0.1", 18099), Handler).serve_forever()
