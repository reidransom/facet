"""Exercise an extracted release binary on its native OS."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


def check(binary, root):
    site = root / 'input site'
    rev = site / 'assets-rev'
    rev.mkdir(parents=True)
    image = b'\x00\xff\r\n'
    (rev / 'logo.123.png').write_bytes(image)
    html = '<img src="/assets/logo.png">'
    (site / 'index.html').write_text(html)
    (root / 'manifest.json').write_text('{"/assets/logo.png":"/assets-rev/logo.123.png"}')
    command = [binary, '--config', '-', '--cdn', 'https://cdn.example.com/',
               '--manifest', 'manifest.json', '--out']
    out = root / 'out'
    out.mkdir()
    (out / 'stale.txt').write_text('previous build')
    result = subprocess.run([*command, out.name, site.name], cwd=root, check=True, stdout=subprocess.PIPE)
    url = 'https://cdn.example.com/logo.123.png'
    assert json.loads(result.stdout) == {'/assets/logo.png': url}
    assert (out / 'index.html').read_text() == f'<img src="{url}">'
    assert (out / 'assets-rev' / 'logo.123.png').read_bytes() == image
    assert not (out / 'stale.txt').exists()
    assert subprocess.run([*command, site.name, site.name], cwd=root).returncode == 1
    assert (site / 'index.html').read_text() == html


if __name__ == '__main__':
    with TemporaryDirectory() as tmp:
        check(Path(sys.argv[1]).resolve(strict=True), Path(tmp))
