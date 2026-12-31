#!/usr/bin/env python3
"""Read an Asterwake app report or group matching reports with your own GitHub CLI account."""
import argparse
import base64
import gzip
import hashlib
import io
import itertools
import json
import re
import subprocess
import sys
import zlib


MARKER = re.compile(r'<!-- Asterwake ([A-Z2-9]{4}-[A-Z2-9]{4}) -->\r?\n')


class InvalidAttachment(ValueError):
    """A malformed report can be skipped during a scan. GitHub failures stop the scan."""


def github(path):
    args = ['gh', 'api', '--hostname', 'github.com', '--method', 'GET', path]
    return json.loads(subprocess.check_output(args, timeout=60))


def check_repo(repo):
    if not re.fullmatch(r'[A-Za-z0-9_-]+/[A-Za-z0-9_-][A-Za-z0-9_.-]*', repo):
        raise ValueError('Expected an owner/repository')
    root = 'repos/' + repo
    if github(root).get('private') is not True:
        raise ValueError('Only private repositories are supported')


def attachment(repo, body):
    match = MARKER.match(body)
    if not match:
        raise InvalidAttachment('No app report on this issue')
    # Construct our own Contents API path. Never follow arbitrary URLs from an issue.
    link = (r'^\[Log\]\(https://github\.com/' + re.escape(repo)
            + r'/blob/([A-Za-z0-9_.-]+)/(reports/\d{4}/\d\d/\d\d/' + match[1] + r'\.log\.gz)\)')
    found = re.findall(link, body, re.MULTILINE)
    if len(found) != 1 or found[0][0] in ('.', '..'):
        raise InvalidAttachment('Missing or ambiguous log link')
    branch, path = found[0]
    item = github(f'repos/{repo}/contents/{path}?ref={branch}')
    try:
        return decode_log(item)
    except (ValueError, gzip.BadGzipFile, EOFError, zlib.error) as error:
        raise InvalidAttachment(str(error)) from error


def decode_log(item):
    if item.get('type') != 'file' or item.get('encoding') != 'base64':
        raise ValueError('Expected a compressed report attachment')
    data = base64.b64decode(''.join(item.get('content', '').split()), validate=True)
    if not data or len(data) != item.get('size') or len(data) > 192 * 1024:
        raise ValueError('Invalid attachment size')
    with gzip.GzipFile(fileobj=io.BytesIO(data)) as gz:
        log = gz.read(512 * 1024 + 1)
    if not log or len(log) > 512 * 1024 or b'\0' in log:
        raise ValueError('Invalid log')
    return log.decode('utf-8')


def read_log(repo, number):
    if number <= 0:
        raise ValueError('Expected a positive issue number')
    check_repo(repo)
    body = github(f'repos/{repo}/issues/{number}').get('body') or ''
    log = attachment(repo, body)
    # A report is untrusted text even when it comes from a private repository.
    return ''.join(c if c.isprintable() or c == '\n' else ' ' for c in log)


def submissions(repo, limit):
    """Newest open issues first. Ignore pull requests, unrelated issues and repeats between pages."""
    if limit < 1:
        raise ValueError('Expected a positive issue limit')
    check_repo(repo)
    size = min(limit, 100)
    seen = set()
    for page in itertools.count(1):
        batch = github(f'repos/{repo}/issues?state=open&sort=created&direction=desc&per_page={size}&page={page}')
        before = len(seen)
        for issue in batch:
            number = issue['number']
            if number in seen:
                continue
            seen.add(number)
            if 'pull_request' in issue:
                continue
            body = (issue.get('body') or '').replace('\r\n', '\n')
            if MARKER.match(body):
                yield number, body
            limit -= 1
            if not limit:
                return
        if len(batch) < size:
            return
        if len(seen) == before:
            raise ValueError('GitHub repeated a page of open issues')


def reference(number, body):
    # The Worker wraps a note, if present, in its own block before the device facts.
    header, _, links = body.partition('\n[Log](')
    details = ['note'] if header.count('```text') > 1 else []
    pictures = links.partition('\n')[0].count('[Screenshot ')
    if pictures:
        details.append(f'{pictures} picture' + ('s' if pictures != 1 else ''))
    return f'#{number}' + (' (' + ', '.join(details) + ')' if details else '')


def crash_location(body, log):
    """Conservative lead across runs. Never group by a signal or an absolute address alone."""
    header, _, links = body.partition('\n[Log](')
    digest = links.partition('<details><summary>Diagnostic summary</summary>')[2]
    titles = re.findall(r'^Asterwake \S+   ([0-9a-fA-F]{16})   (?:Manual|Automatic)$', header, re.M)
    build = re.search(r'^\[nxlaunch\] build (Asterwake .+)$', log, re.M)
    main = re.search(r'^\[nxlaunch\] run version=(\d+ main=[a-fA-F0-9]{16})\b', log, re.M)
    signal = re.search(r'^\[dm\] CRASH sig=([1-9]\d?)\b', log, re.M)
    frames = re.search(r'^Native frames: (.+)$', digest, re.M)
    if titles and build and main and signal and frames:
        guest = re.findall(r'\b(?:main|sdk|subsdk\d*|rtld)\+0x[0-9a-fA-F]+\b', frames[1])
        if guest:
            return titles[-1], build[1], main[1], signal[1], tuple(guest)
    return None


def groups(repo, limit):
    logs, crashes, refs = {}, {}, {}
    skipped = 0
    for number, body in submissions(repo, limit):
        try:
            log = attachment(repo, body)
        except InvalidAttachment:
            print(f'Skipped #{number} (invalid log attachment)', file=sys.stderr)
            skipped += 1
            continue
        # Compare the actual uncompressed bytes, before terminal display substitutions.
        key = hashlib.sha256(log.encode('utf-8')).digest()
        logs.setdefault(key, []).append(number)
        refs[number] = reference(number, body)
        location = crash_location(body, log)
        if location:
            crashes.setdefault(location, {})[number] = key
    summary = f'{len(refs)} reports, {len(logs)} distinct logs'
    lines = [f'{summary}, {skipped} skipped' if skipped else summary]
    for numbers in logs.values():
        if len(numbers) > 1:
            lines.append('Identical log: ' + ', '.join(refs[n] for n in sorted(numbers)))
    for runs in crashes.values():
        count = len(set(runs.values()))
        if count > 1:
            lines.append(f'Matching crash frames ({count} distinct logs): ' +
                         ', '.join(refs[n] for n in sorted(runs)))
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('-R', '--repo', required=True, help='private reports repository (owner/repository)')
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('number', nargs='?', type=int, help='issue number')
    action.add_argument('--groups', nargs='?', const=100, type=int, metavar='N',
                        help='group logs from the newest N open issues (default 100)')
    args = parser.parse_args()
    try:
        if args.groups is None:
            print(read_log(args.repo, args.number))
        else:
            print('\n'.join(groups(args.repo, args.groups)))
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        sys.exit(f'Cannot read report. {error}')


if __name__ == '__main__':
    main()
