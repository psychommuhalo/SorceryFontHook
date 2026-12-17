"""Check local Markdown destinations against the Git index. Run at the repository root."""

from __future__ import annotations

import os
import posixpath
import subprocess
import sys
from html.parser import HTMLParser
from pathlib import Path, PurePosixPath
from urllib.parse import unquote, urlsplit

from markdown_it import MarkdownIt


class HTMLLinks(HTMLParser):
    def __init__(self):
        super().__init__()
        self.links = []
        self.code_depth = 0

    def handle_starttag(self, tag, attrs):
        if tag in {'pre', 'code'}:
            self.code_depth += 1
        if not self.code_depth:
            self.links.extend(value for attr, value in attrs if attr in {'href', 'src'} and value)

    def handle_endtag(self, tag):
        if tag in {'pre', 'code'} and self.code_depth:
            self.code_depth -= 1


def destinations(text, parser):
    env = {}
    tokens = parser.parse(text, env)
    html = HTMLLinks()
    for token in tokens:
        for child in token.children or [token]:
            if child.type in {'html_inline', 'html_block'}:
                html.feed(child.content)
            elif not html.code_depth and child.type in {'link_open', 'image'}:
                yield child.attrGet('href' if child.type == 'link_open' else 'src')
    html.close()
    yield from html.links
    for definition in env.get('references', {}).values():
        yield definition['href']


def check(root):
    raw = subprocess.check_output(['git', 'ls-files', '-z'], cwd=root)
    tracked = {os.fsdecode(name) for name in raw.split(b'\0') if name}
    directories = {str(parent) for name in tracked for parent in PurePosixPath(name).parents}
    documents = sorted(name for name in tracked if PurePosixPath(name).suffix.lower() in {'.md', '.markdown', '.mdown', '.mkd'})
    errors = []
    parser = MarkdownIt('commonmark').enable(['table', 'strikethrough'])
    for name in documents:
        try:
            text = (root / name).read_text(encoding='utf-8-sig')
        except (OSError, UnicodeError) as exc:
            errors.append(f'{name}: {exc}')
            continue
        for dest in sorted(set(destinations(text, parser))):
            url = urlsplit(dest)
            if url.scheme or url.netloc or not url.path or url.path.startswith('/'):
                continue
            path = unquote(url.path)
            target = posixpath.normpath(posixpath.join(posixpath.dirname(name), path))
            if target not in tracked and target not in directories:
                errors.append(f'{name}: {dest} -> {target} (not in Git index)')
            elif not (root / target).exists() or (path.endswith('/') and target not in directories):
                errors.append(f'{name}: {dest} -> {target} (missing in checkout)')
    return len(documents), errors


if __name__ == '__main__':
    count, problems = check(Path.cwd())
    print(f'{count} tracked Markdown documents, {len(problems)} link errors')
    for problem in problems:
        print(problem, file=sys.stderr)
    sys.exit(bool(problems))
