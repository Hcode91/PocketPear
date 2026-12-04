#!/usr/bin/env python3
"""Keeps problem reports to logs and screenshots.

Runs on every new or edited issue and comment. Screenshots and videos (GitHub's image and video
uploads) are kept, and so are uploaded files that are really logs:
  - .txt and .log files that are text;
  - .zip files that hold only text logs (PocketRelic's own log export), small enough to be logs.
Any other uploaded file, and any link to a game, firmware or archive file elsewhere, is taken out
of the post and replaced with a note, and a comment says why. Nothing else is changed.

Needs GITHUB_TOKEN, GITHUB_REPOSITORY and GITHUB_EVENT_PATH (all set by Actions).
"""
import io
import json
import os
import re
import sys
import urllib.parse
import urllib.request
import zipfile

TEXT_FILES = ('.txt', '.log')
TEXT_IN_ZIP = ('.txt', '.log', '.json', '.xml', '.csv', '.md', '.ini', '.cfg', '.plist', '.trace')
# Game, firmware and archive files linked from anywhere, not only uploads.
BLOCKED = ('.apk', '.apks', '.xapk', '.apkm', '.aab', '.obb', '.xap', '.appx', '.appxbundle', '.msix',
           '.ipa', '.ipsw', '.dmg', '.app', '.deb', '.iso', '.cso', '.chd', '.pkg', '.nsp', '.xci',
           '.zip', '.7z', '.rar', '.tar', '.gz', '.tgz', '.bz2', '.xz', '.zst', '.001', '.bin', '.img',
           '.exe', '.dll', '.so', '.dylib', '.jar')
MAX_DOWNLOAD = 30 << 20          # GitHub's own upload limit is 25 MB
MAX_ZIP_FILES, MAX_ZIP_TEXT = 200, 50 << 20

UPLOAD = re.compile(r'https://github\.com/(?:user-attachments/files/\d+/|[\w.-]+/[\w.-]+/files/\d+/)[^\s)\]>"\']+')
ANY_URL = re.compile(r'https?://[^\s)\]>"\']+')
MD_LINK = r'!?\[[^\]]*\]\(\s*{}\s*\)'


def name_of(url):
    path = urllib.parse.urlparse(url).path
    return urllib.parse.unquote(path.rsplit('/', 1)[-1])


def fetch(url):
    req = urllib.request.Request(url, headers={'User-Agent': 'report-check'})
    with urllib.request.urlopen(req, timeout=60) as r:
        data = r.read(MAX_DOWNLOAD + 1)
    if len(data) > MAX_DOWNLOAD:
        raise ValueError('too large')
    return data


def is_text(data):
    head = data[:65536]
    if b'\0' in head:
        return False
    try:
        head.decode('utf-8')
        return True
    except UnicodeDecodeError as e:
        return e.start > len(head) - 4          # a character cut off at the end of the sample


def zip_is_logs(data):
    try:
        z = zipfile.ZipFile(io.BytesIO(data))
    except zipfile.BadZipFile:
        return False, 'not a readable zip'
    files = [i for i in z.infolist() if not i.is_dir()]
    if not files or len(files) > MAX_ZIP_FILES:
        return False, 'not a log export'
    total = 0
    for i in files:
        if not i.filename.lower().endswith(TEXT_IN_ZIP):
            return False, f'it contains {i.filename}'
        total += i.file_size
        if total > MAX_ZIP_TEXT:
            return False, 'too large for logs'
        with z.open(i) as f:
            if not is_text(f.read(65536)):
                return False, f'{i.filename} is not text'
    return True, ''


def verdict(url):
    """None to keep the link, or the reason it was taken out."""
    name = name_of(url)
    low = name.lower()
    if UPLOAD.fullmatch(url):
        if low.endswith(TEXT_FILES):
            try:
                return None if is_text(fetch(url)) else f'{name} is not a text log'
            except Exception:
                return None                        # could not check: leave it for a person
        if low.endswith('.zip'):
            try:
                ok, why = zip_is_logs(fetch(url))
            except Exception:
                return None
            return None if ok else f'{name}: {why}'
        return f'{name} is not a log or a screenshot'
    own = f'https://github.com/{os.environ.get("GITHUB_REPOSITORY", "")}/'.lower()
    if low.endswith(BLOCKED) and not url.lower().startswith(own):   # the app's own releases are fine
        return f'a link to {name}'
    return None


def clean(body):
    removed = []
    for url in sorted(set(ANY_URL.findall(body or '')), key=len, reverse=True):
        url = url.rstrip('.,;:')
        why = verdict(url)
        if why is None:
            continue
        removed.append(why)
        note = f'*(removed: {why}. Reports take logs and screenshots only)*'
        body = re.sub(MD_LINK.format(re.escape(url)), note, body)
        body = body.replace(url, note)
    return body, removed


def api(method, path, payload=None):
    req = urllib.request.Request(
        f'https://api.github.com/repos/{os.environ["GITHUB_REPOSITORY"]}{path}', method=method,
        data=json.dumps(payload).encode() if payload is not None else None,
        headers={'Authorization': f'Bearer {os.environ["GITHUB_TOKEN"]}', 'Accept': 'application/vnd.github+json',
                 'Content-Type': 'application/json', 'User-Agent': 'report-check'})
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.load(r)


def main():
    event = json.load(open(os.environ['GITHUB_EVENT_PATH']))
    issue = event['issue']
    if 'comment' in event:
        post, path = event['comment'], f'/issues/comments/{event["comment"]["id"]}'
    else:
        post, path = issue, f'/issues/{issue["number"]}'
    body, removed = clean(post.get('body') or '')
    if not removed:
        print('nothing to remove')
        return
    api('PATCH', path, {'body': body})
    user = post['user']['login']
    lines = '\n'.join(f'- {r}' for r in removed)
    api('POST', f'/issues/{issue["number"]}/comments', {'body':
        f'Thanks for the report, @{user}. Reports can only take logs (`.txt` files, or the app\'s own log '
        f'export) and screenshots, so these were taken out:\n\n{lines}\n\n'
        'Please don\'t share game, firmware or other copyrighted files here. The log is what helps.'})
    print('removed:', removed)


if __name__ == '__main__':
    sys.exit(main())
