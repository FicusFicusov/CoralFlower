"""Exercise the showcase updater against a temporary catalog and mock HTTP."""

import io
import json
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from datetime import date
from pathlib import Path
from unittest.mock import patch
from urllib.error import URLError
from urllib.parse import urlsplit

from tools import videos_update


FIRST = "hmYPh5CYtWw"
SECOND = "rT25I17RFK8"
SHORT = "3E7KThcTBic"
JPEG = b"\xff\xd8\xff\xe0fake jpeg\xff\xd9"


def video(video_id, views, likes):
    return {
        "id": video_id,
        "start": 0,
        "title": "Jam – Café",
        "author": "Artist",
        "author_url": "https://www.youtube.com/@artist",
        "tags": ["jam"],
        "format": "video",
        "views": views,
        "likes": likes,
        "added": "2024-01-01",
    }


def response(url):
    host = urlsplit(url).hostname
    if host == "returnyoutubedislikeapi.com":
        return b'{"viewCount": 320, "likes": 20}'
    if host == "noembed.com":
        return json.dumps({
            "title": "New title", "author_name": "New artist",
            "author_url": "https://www.youtube.com/@new",
        }).encode()
    if host == "i.ytimg.com":
        return JPEG
    raise AssertionError(f"Unexpected HTTP destination: {url}")


class ParseTests(unittest.TestCase):
    def test_video_links(self):
        cases = [
            ("https://www.youtube.com/watch?si=byEmnFN-KIXP4ysp&t=267&v=hmYPh5CYtWw&feature=youtu.be",
             (FIRST, 267, "video")),
            ("https://www.youtube.com/shorts/3E7KThcTBic", (SHORT, 0, "short")),
            ("https://www.youtube.com/watch?v=rT25I17RFK8&list=RDrT25I17RFK8&start_radio=1",
             (SECOND, 0, "video")),
            (f"https://youtu.be/{FIRST}?t=1m30s", (FIRST, 90, "video")),
            (f"https://www.youtube.com/watch?v={FIRST}&start=120", (FIRST, 120, "video")),
        ]
        for url, expected in cases:
            with self.subTest(url=url):
                self.assertEqual(videos_update.parse_url(url), expected)


class CatalogTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.catalog = self.root / "videos.json"
        self.thumbs = self.root / "videos" / "thumbs"
        self.data = {
            "updated": date.today().isoformat(),
            "hashtag": "#CoralFlower",
            "channel": {"name": "Artist", "handle": "@artist",
                        "url": "https://www.youtube.com/@artist",
                        "subscribe": "https://www.youtube.com/@artist?sub_confirmation=1"},
            "tags": {"jam": "Jam", "review": "Review", "short": "Short"},
            "creators": [video(FIRST, 500, 1)],
            "official": [],
            "elsewhere": [],
        }
        self.save()
        http = patch.object(videos_update, "fetch", side_effect=response)
        self.fetch = http.start()
        self.addCleanup(http.stop)

    def save(self):
        self.catalog.write_text(json.dumps(self.data, indent=1, ensure_ascii=False) + "\n",
                                encoding="utf-8")

    def invoke(self, *args):
        output = io.StringIO()
        with redirect_stderr(output), redirect_stdout(output):
            status = videos_update.main(list(args), catalog=self.catalog)
        return status, output.getvalue()

    def load(self):
        return json.loads(self.catalog.read_bytes())

    def snapshot(self):
        return {str(p.relative_to(self.root)): p.read_bytes() if p.is_file() else None
                for p in self.root.rglob("*")}

    def test_add_official_short_and_remove(self):
        status, output = self.invoke("--add", f"https://www.youtube.com/shorts/{SHORT}?t=3",
                                     "--tags", "jam,review", "--official", "--note", "Solo")
        self.assertEqual(status, 0, output)
        added, = self.load()["official"]
        self.assertEqual(added, {
            "id": SHORT, "start": 3, "title": "New title", "author": "New artist",
            "author_url": "https://www.youtube.com/@new", "tags": ["jam", "review", "short"],
            "format": "short", "note": "Solo", "views": 320, "likes": 20,
            "added": date.today().isoformat(),
        })
        canonical = json.dumps(self.load(), indent=1, ensure_ascii=False) + "\n"
        self.assertEqual(self.catalog.read_text(encoding="utf-8"), canonical)
        self.assertEqual((self.thumbs / f"{SHORT}.jpg").read_bytes(), JPEG)
        status, output = self.invoke("--remove", SHORT)
        self.assertEqual(status, 0, output)
        self.assertEqual(self.load()["official"], [])
        self.assertEqual(self.load()["creators"][0]["id"], FIRST)

    def test_duplicate_across_sections_and_unknown_tag(self):
        before = self.snapshot()
        for args in [
            ("--add", f"https://youtu.be/{FIRST}", "--official"),
            ("--add", f"https://youtu.be/{SHORT}", "--tags", "invalid"),
        ]:
            with self.subTest(args=args):
                status, output = self.invoke(*args)
                self.assertEqual(status, 1, output)
                self.assertEqual(self.snapshot(), before)
                if "invalid" in args:
                    for key in self.data["tags"]:
                        self.assertIn(key, output)
        self.fetch.assert_not_called()

    def test_offline_sorts_each_section_by_weighted_score(self):
        self.data["creators"].append(video(SECOND, 100, 10))
        self.data["official"] = [video(SHORT, 1, 0), video("JIJYiuF-H4U", 100, 1)]
        self.save()
        status, output = self.invoke("--offline")
        self.assertEqual(status, 0, output)
        data = self.load()
        self.assertEqual([v["id"] for v in data["creators"]], [SECOND, FIRST])
        self.assertEqual([v["id"] for v in data["official"]], ["JIJYiuF-H4U", SHORT])
        self.assertIn(SHORT, output)
        self.fetch.assert_not_called()

    def test_partial_failure_preserves_values_and_continues(self):
        self.data["creators"].append(video(SECOND, 25, 2))
        self.save()

        def flaky(url):
            if FIRST in url:
                raise URLError("unreachable")
            return response(url)

        self.fetch.side_effect = flaky
        status, output = self.invoke()
        self.assertEqual(status, 0, output)
        entries = {v["id"]: v for v in self.load()["creators"]}
        self.assertEqual(entries[FIRST], self.data["creators"][0])
        self.assertEqual((entries[SECOND]["views"], entries[SECOND]["likes"]), (320, 20))
        self.assertIn(FIRST, output)
        self.assertFalse(any(urlsplit(call.args[0]).hostname == "noembed.com"
                             for call in self.fetch.call_args_list))

    def test_metadata_refills_only_missing_fields_unless_requested(self):
        del self.data["creators"][0]["author"]
        self.save()
        status, output = self.invoke()
        self.assertEqual(status, 0, output)
        entry = self.load()["creators"][0]
        self.assertEqual(entry["author"], "New artist")
        self.assertEqual(entry["title"], "Jam – Café")
        self.assertEqual(entry["author_url"], "https://www.youtube.com/@artist")
        self.fetch.reset_mock()
        status, output = self.invoke("--refresh-titles")
        self.assertEqual(status, 0, output)
        self.assertEqual(self.load()["creators"][0]["title"], "New title")
        self.assertFalse(any(urlsplit(call.args[0]).hostname == "i.ytimg.com"
                             for call in self.fetch.call_args_list))

    def test_dry_run_changes_neither_json_nor_thumbnails(self):
        before = self.snapshot()
        status, output = self.invoke("--dry-run", "--add", f"https://youtu.be/{SHORT}")
        self.assertEqual(status, 0, output)
        self.assertIn(SHORT, output)
        self.assertEqual(self.snapshot(), before)

    def test_unchanged_json_round_trip_is_byte_identical(self):
        before = self.catalog.read_bytes()
        status, output = self.invoke("--offline")
        self.assertEqual(status, 0, output)
        self.assertEqual(self.catalog.read_bytes(), before)
        self.fetch.assert_not_called()

    def test_existing_noncanonical_layout_survives_unchanged_run(self):
        original = json.dumps(self.data, ensure_ascii=False).encode() + b"\n"
        self.catalog.write_bytes(original)
        status, output = self.invoke("--offline")
        self.assertEqual(status, 0, output)
        self.assertEqual(self.catalog.read_bytes(), original)

    def test_invalid_catalog_is_rejected_without_writes(self):
        for field, bad_value in [("tags", ["missing"]), ("format", "film"), ("start", -1)]:
            with self.subTest(field=field):
                self.data["creators"] = [video(FIRST, 1, 1)]
                self.data["creators"][0][field] = bad_value
                self.save()
                before = self.snapshot()
                status, output = self.invoke("--offline")
                self.assertEqual(status, 1, output)
                self.assertEqual(self.snapshot(), before)
        self.fetch.assert_not_called()


if __name__ == "__main__":
    unittest.main()
