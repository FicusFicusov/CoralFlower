# CoralFlower video showcase

The site lists creator and official videos from `web/videos.json`. Each list ranks videos by `likes × 50 + views`, highest first.
Run these commands from the repository root with Python 3.

| To | Run |
|---|---|
| Refresh counts, fill missing credits and download missing thumbnails | `python3 tools/videos_update.py` |
| Also refresh existing titles and author details | `python3 tools/videos_update.py --refresh-titles` |
| Add a creator video (replace the example URL with a new video) | `python3 tools/videos_update.py --add 'https://youtu.be/hmYPh5CYtWw?t=267' --tags review --note 'CoralFlower from 4:27'` |
| Add to the official list | `python3 tools/videos_update.py --add 'https://www.youtube.com/shorts/wbLWAtoVnyo' --official` |
| Remove an entry by ID, keeping its cached thumbnail | `python3 tools/videos_update.py --remove hmYPh5CYtWw` |
| Preview changes without writing files | `python3 tools/videos_update.py --dry-run` |
| Sort and validate using local data only | `python3 tools/videos_update.py --offline` |

Use comma-separated tag keys from `web/videos.json`. Shorts links receive the `short` tag automatically.
Combine `--offline --dry-run` for a read-only local check. Add, remove and title refresh commands run separately from offline sorting.
The updater never contacts youtube.com. Return YouTube Dislike supplies counts, noembed.com supplies credits, and i.ytimg.com supplies thumbnails.
