from pathlib import Path
import gzip
import re
import shutil
import subprocess

root = Path(__file__).resolve().parent
p = root / 'main'
web = root / 'web'
npm = shutil.which('npm.cmd') or shutil.which('npm')
if not npm or not (web / 'node_modules').is_dir():
    raise SystemExit('Install Node.js 24 and run npm ci in web/ first.')
subprocess.run([npm, 'run', 'build'], cwd=web, check=True)
s = (p / 'index.html').read_text(encoding='utf-8')
for name, path in {
    'QR': p / 'qr.min.js',
    'ENCODER': p / 'drivers/hp1020/encode.js',
    'PLUGIN': p / 'drivers/hp1020/plugin.js',
    'PANEL': p / 'panel.js',
    'ONEPRINT_CSS': web / 'dist/app.css',
    'ONEPRINT_JS': web / 'dist/app.js',
}.items():
    content = path.read_text(encoding='utf-8')
    if name == 'ONEPRINT_JS':
        content = content.replace('</script', r'<\/script')
    s = s.replace('/*' + name + '*/', content)
version = re.search(r'set\(PROJECT_VER "([0-9.]+)"\)', (root / 'CMakeLists.txt').read_text()).group(1)
s = s.replace('{{PROJECT_VER}}', version)
(p / 'web.gz').write_bytes(gzip.compress(s.encode(), mtime=0))
