"""Verify copied delivery binaries and executable SQL from the user guide."""
from pathlib import Path
import hashlib
import json
import os
import re
import subprocess
import uuid

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
DIST = ROOT / 'dist/MiniDB'
DATA = HERE / 'data' / ('delivery-' + uuid.uuid4().hex)
DATA.mkdir(parents=True)
records = []
for name in ('minidb_cli.exe', 'minidb_gui.exe'):
    source = hashlib.sha256((ROOT / 'build-release' / name).read_bytes()).hexdigest()
    delivered = hashlib.sha256((DIST / name).read_bytes()).hexdigest()
    assert source == delivered, name + ' differs from tested Release build'
guide = ROOT / 'docs/user-guide.md'
snippets = re.findall(r'```sql\s*\n(.*?)```', guide.read_text(encoding='utf-8'), re.S)
script = DATA / 'guide.sql'
script.write_text('\n'.join(snippets), encoding='utf-8')
for label, file in [('guide', script), ('demo', DIST / 'examples/demo.sql')]:
    result = subprocess.run([str(DIST / 'minidb_cli.exe'), '--data', str(DATA / label), '--file', str(file)],
                            capture_output=True, text=True, encoding='utf-8', timeout=30)
    records.append(dict(label=label, exit_code=result.returncode, stdout=result.stdout, stderr=result.stderr))
    assert result.returncode == 0, label + ': ' + result.stderr
environment = os.environ.copy()
environment.pop('QT_PLUGIN_PATH', None)
environment['QT_QPA_PLATFORM'] = 'offscreen'
result = subprocess.run([str(DIST / 'minidb_gui.exe'), '--data', str(DATA / 'gui'), '--smoke-test'],
                        capture_output=True, text=True, encoding='utf-8', errors='replace', env=environment, timeout=15)
records.append(dict(label='packaged GUI smoke', exit_code=result.returncode, stdout=result.stdout, stderr=result.stderr))
assert result.returncode == 0, result.stderr
(HERE / 'results').mkdir(exist_ok=True)
(HERE / 'results/delivery-results.json').write_text(json.dumps(records, ensure_ascii=False, indent=2), encoding='utf-8')
print('[PASS] Release/distribution binary hashes, guide SQL, demo SQL, packaged GUI startup')
