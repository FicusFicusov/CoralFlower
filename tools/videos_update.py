"""Maintain the CoralFlower video showcase using the Python standard library."""

import argparse
from datetime import date
from http.client import HTTPException
import json
from pathlib import Path
import re
import sys
from tempfile import NamedTemporaryFile
from urllib.error import URLError
from urllib.parse import parse_qs, urlencode, urlsplit
from urllib.request import build_opener, HTTPRedirectHandler, Request


CATALOG = Path(__file__).resolve().parents[1] / "web/videos.json"
GROUPS = ("creators", "official")
META = ("title", "author", "author_url")
FIELDS = ("id", "start", *META, "tags", "format", "note", "views", "likes", "added")
VIDEO_ID = re.compile(r"[A-Za-z0-9_-]{11}")


def parse_url(url):
    parts = urlsplit(url)
    query = parse_qs(parts.query, keep_blank_values=True)
    host = parts.hostname
    fmt = "video"
    if parts.scheme not in ("https", "http"):
        raise ValueError("expected a YouTube video URL")
    if host == "youtu.be":
        video_id = parts.path[1:]
    elif host in ("youtube.com", "www.youtube.com", "m.youtube.com"):
        if parts.path == "/watch":
            video_id = query.get("v", [""])[0]
        elif parts.path.startswith("/shorts/"):
            video_id = parts.path[len("/shorts/"):]
            fmt = "short"
        else:
            raise ValueError("expected a watch or shorts URL")
    else:
        raise ValueError("expected a YouTube video URL")
    if not VIDEO_ID.fullmatch(video_id):
        raise ValueError("invalid YouTube video ID")
    timestamp = query.get("t", query.get("start", ["0"]))[0]
    if re.fullmatch(r"[0-9]+", timestamp):
        start = int(timestamp)
    else:
        match = re.fullmatch(r"(?:(\d+)h)?(?:(\d+)m)?(?:(\d+)s)?", timestamp)
        if not timestamp or not match:
            raise ValueError("invalid start time")
        hours, minutes, seconds = (int(n or 0) for n in match.groups())
        start = hours * 3600 + minutes * 60 + seconds
    return video_id, start, fmt


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None  # Never follow a service redirect to youtube.com.


def fetch(url):
    request = Request(url, headers={"User-Agent": "CoralFlower-site-updater"})
    with build_opener(NoRedirect()).open(request, timeout=15) as response:
        return response.read()


def filled(value):
    return isinstance(value, str) and bool(value.strip())


def count(value):
    return type(value) is int and value >= 0


def valid_date(value):
    if not isinstance(value, str):
        return False
    try:
        return date.fromisoformat(value).isoformat() == value
    except ValueError:
        return False


def check_tags(keys, labels):
    if not isinstance(keys, list) or any(not filled(k) or k not in labels for k in keys):
        raise ValueError(f"invalid tags {keys!r}; valid keys: {', '.join(labels)}")


def validate(data, allow_missing_meta=False):
    if not isinstance(data, dict):
        raise ValueError("expected a catalog object")
    if not valid_date(data.get("updated")) or not filled(data.get("hashtag")):
        raise ValueError("missing or invalid updated/hashtag")
    for field in ("channel", "tags"):
        if not isinstance(data.get(field), dict):
            raise ValueError(f"expected an object for {field}")
    if any(not filled(k) or not filled(v) for k, v in data["tags"].items()):
        raise ValueError("expected nonempty tag keys and labels")
    if not isinstance(data.get("elsewhere"), list):
        raise ValueError("expected elsewhere list")
    for key in ("name", "handle", "url", "subscribe"):
        if not filled(data["channel"].get(key)):
            raise ValueError(f"missing channel.{key}")
    for link in data["elsewhere"]:
        if not isinstance(link, dict) or not all(filled(link.get(k)) for k in ("title", "site", "url")):
            raise ValueError("invalid elsewhere link")
    seen = set()
    for group in GROUPS:
        if not isinstance(data.get(group), list):
            raise ValueError(f"expected {group} list")
        for entry in data[group]:
            if not isinstance(entry, dict):
                raise ValueError(f"invalid entry in {group}")
            vid = entry.get("id")
            if not filled(vid) or not VIDEO_ID.fullmatch(vid):
                raise ValueError(f"invalid id in {group}: {vid!r}")
            if vid in seen:
                raise ValueError(f"duplicate id: {vid}")
            seen.add(vid)
            check_tags(entry.get("tags"), data["tags"])
            if entry.get("format") not in ("video", "short"):
                raise ValueError(f"{vid}: invalid format")
            if "note" in entry and not isinstance(entry["note"], str):
                raise ValueError(f"{vid}: invalid note")
            if not valid_date(entry.get("added")):
                raise ValueError(f"{vid}: invalid added date")
            for field in ("start", "views", "likes"):
                if not count(entry.get(field)):
                    raise ValueError(f"{vid}: invalid {field}")
            if not allow_missing_meta:
                for field in META:
                    if not filled(entry.get(field)):
                        raise ValueError(f"{vid}: missing {field}")


def warn(message):
    print(f"warning: {message}", file=sys.stderr)


def refresh(entry, refresh_titles, thumb, pending):
    vid = entry["id"]
    failures = (OSError, URLError, HTTPException, ValueError, KeyError, TypeError)
    try:
        counts = json.loads(fetch("https://returnyoutubedislikeapi.com/votes?videoId=" + vid))
        views, likes = counts["viewCount"], counts["likes"]
        if not count(views) or not count(likes):
            raise ValueError("invalid counts")
        entry.update(views=views, likes=likes)
    except failures as exc:
        warn(f"{vid} counts: {exc}")
    missing = [key for key in META if refresh_titles or not filled(entry.get(key))]
    if missing:
        try:
            url = "https://www.youtube.com/watch?v=" + vid
            meta = json.loads(fetch("https://noembed.com/embed?" + urlencode({"url": url})))
            values = {key: meta["author_name" if key == "author" else key] for key in missing}
            if not all(map(filled, values.values())):
                raise ValueError("incomplete metadata")
            entry.update(values)
        except failures as exc:
            warn(f"{vid} metadata: {exc}")
    if not thumb.is_file():
        try:
            picture = fetch(f"https://i.ytimg.com/vi/{vid}/hqdefault.jpg")
            if not picture:
                raise ValueError("empty thumbnail")
            pending[thumb] = picture
        except failures as exc:
            warn(f"{vid} thumbnail: {exc}")


def replace_file(path, content):
    path.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(dir=path.parent, delete=False) as stream:
        temp = Path(stream.name)
    try:
        temp.write_bytes(content)
        temp.chmod(path.stat().st_mode & 0o777 if path.exists() else 0o644)
        temp.replace(path)
    finally:
        if temp.exists():
            temp.unlink()


def run(args, catalog):
    original = catalog.read_bytes()
    data = json.loads(original)
    updating = not (args.offline or args.remove)
    validate(data, allow_missing_meta=updating)
    previous_date = data["updated"]
    today = date.today().isoformat()
    entries = [entry for group in GROUPS for entry in data[group]]
    before = {e["id"]: (e["views"], e["likes"]) for e in entries}
    targets = entries if updating else []
    if args.add:
        vid, start, fmt = parse_url(args.add)
        if vid in before:
            raise ValueError(f"duplicate id: {vid}")
        keys = [k.strip() for k in args.tags.split(",")] if args.tags else []
        if fmt == "short" and "short" not in keys:
            keys.append("short")
        check_tags(keys, data["tags"])
        entry = dict(id=vid, start=start, title="", author="", author_url="",
                     tags=keys, format=fmt)
        if args.note is not None:
            entry["note"] = args.note
        entry.update(views=None, likes=None, added=today)
        data["official" if args.official else "creators"].append(entry)
        targets = [entry]
    elif args.remove:
        if args.remove not in before:
            raise ValueError(f"unknown id: {args.remove}")
        for group in GROUPS:
            data[group] = [e for e in data[group] if e["id"] != args.remove]

    thumbs = catalog.parent / "videos/thumbs"
    pending = {}
    metadata_changes = {}
    for entry in targets:
        old_meta = {key: entry.get(key) for key in META}
        had_missing_keys = any(key not in entry for key in META)
        refresh(entry, args.refresh_titles, thumbs / (entry["id"] + ".jpg"), pending)
        metadata_changes[entry["id"]] = [
            f"{key}: {old_meta[key]!r} -> {entry.get(key)!r}" for key in META
            if old_meta[key] != entry.get(key)
        ]
        if had_missing_keys:
            ordered = {k: entry[k] for k in FIELDS if k in entry}
            ordered.update(entry)
            entry.clear()
            entry.update(ordered)
    validate(data)
    print("Preview" if args.dry_run else "Showcase")
    print("ID           Views (old -> new)   Likes (old -> new)")
    if args.remove:
        print(f"{args.remove}  removed")
    for group in GROUPS:
        data[group].sort(key=lambda e: e["likes"] * 50 + e["views"], reverse=True)
        for entry in data[group]:
            vid = entry["id"]
            old_views, old_likes = before.get(vid, ("-", "-"))
            print(f"{vid}  {old_views} -> {entry['views']}   {old_likes} -> {entry['likes']}")
            for change in metadata_changes.get(vid, []):
                print(f"  {change}")
            thumb = thumbs / (vid + ".jpg")
            if thumb in pending:
                print(f"  new thumbnail: {thumb.name}")
            elif not thumb.is_file():
                warn(f"{vid}: missing thumbnail")
        print(f"{group}: " + ", ".join(e["id"] for e in data[group]))
    if not args.offline:
        data["updated"] = today
        if today != previous_date:
            print(f"updated: {previous_date} -> {today}")
    if not args.dry_run:
        for path, content in pending.items():
            replace_file(path, content)
        if data != json.loads(original):
            replace_file(catalog, (json.dumps(data, indent=1, ensure_ascii=False) + "\n").encode())


def main(argv=None, *, catalog=CATALOG):
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--add", metavar="URL")
    action.add_argument("--remove", metavar="ID")
    parser.add_argument("--tags")
    parser.add_argument("--official", action="store_true")
    parser.add_argument("--note")
    for flag in ("--refresh-titles", "--dry-run", "--offline"):
        parser.add_argument(flag, action="store_true")
    args = parser.parse_args(argv)
    try:
        if not args.add and (args.tags is not None or args.official or args.note is not None):
            raise ValueError("--tags, --official and --note require --add")
        if args.offline and (args.add or args.remove or args.refresh_titles):
            raise ValueError("--offline only sorts and validates")
        run(args, Path(catalog))
    except (ValueError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
