import subprocess
import tempfile
import unittest
from pathlib import Path

from compiler.check_markdown_links import check


class TrackedMarkdownTests(unittest.TestCase):
    def test_index_membership_and_markdown_syntax(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(['git', 'init', '-q'], cwd=root, check=True)
            docs = root / 'docs'
            docs.mkdir()
            (docs / '图 (2)#.png').touch()
            (root / 'file.txt').touch()
            (docs / 'README.MD').write_text('''\
[space](<图 (2)%23.png#preview>) and ![image](%E5%9B%BE%20(2)%23.png "title")
[file](../file.txt?raw=1#part) [directory](../docs/) [here](#anchor)
[reference][ok] ![picture][ok]

[ok]: <图 (2)%23.png>
[unused]: missing-ref.txt

[bad](untracked.txt) [outside](../../file.txt) [case](../FILE.txt)
![missing image](missing.png) <a href="missing-html.txt">link</a>
`[example](inline.txt)` [external](https://example.com) [cdn](//example.com/image)

~~~md
[example](code.md)
~~~

    [example](indented.md)

<!-- [draft](comment.md) -->
<pre><a href="sample.txt">sample</a></pre>
''', encoding='utf-8')
            subprocess.run(['git', 'add', '--', 'docs', 'file.txt'], cwd=root, check=True)
            (docs / 'untracked.txt').touch()
            (docs / 'local.md').write_text('[local](another-missing.txt)', encoding='utf-8')
            count, errors = check(root)
            self.assertEqual(count, 1)
            self.assertEqual({line.split(': ', 1)[1].split(' -> ')[0] for line in errors}, {
                'missing-ref.txt', 'untracked.txt', '../../file.txt', '../FILE.txt', 'missing.png', 'missing-html.txt',
            })
            subprocess.run(['git', 'add', '--', 'docs/untracked.txt'], cwd=root, check=True)
            _, errors = check(root)
            self.assertFalse(any('untracked.txt' in line for line in errors))
