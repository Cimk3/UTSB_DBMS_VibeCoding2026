"""CLI checks. All generated data/results stay under tests/review/."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import uuid

HERE = Path(__file__).resolve().parent
EXE = Path(sys.argv[1]).resolve()
DATA = HERE / 'data' / ('cli-' + uuid.uuid4().hex)
DATA.mkdir(parents=True)
RESULTS = []

def run(*args, stdin=None, data=DATA):
    result = subprocess.run([str(EXE), '--data', str(data), *args], input=stdin,
                            text=True, encoding='utf-8', capture_output=True, timeout=30)
    RESULTS.append(dict(args=args, returncode=result.returncode,
                        stdout=result.stdout, stderr=result.stderr))
    return result

def execute(sql, *args, data=DATA):
    result = run('--execute', sql, *args, data=data)
    assert result.returncode == 0, result.stderr
    return result

def legacy_snapshot():
    def string(value):
        value = value.encode()
        return struct.pack('<I', len(value)) + value
    payload = (b'MINIDB01' + string('legacy') + struct.pack('<I', 1) + string('t') +
               struct.pack('<qI', 2, 1) + string('id') + struct.pack('<BI3B', 1, 255, 1, 1, 1) +
               string('') + string('') + struct.pack('<IqI', 1, 1, 1) +
               struct.pack('<BBqd', 1, 0, 7, 0.0) + string('') + struct.pack('<B', 0) +
               struct.pack('<I', 1) + string('idx_legacy') + string('id') + struct.pack('<B', 0))
    checksum = 2166136261
    for byte in payload:
        checksum = ((checksum ^ byte) * 16777619) & 0xffffffff
    header = b'MDBP' + struct.pack('<IIII', 0, len(payload), 1, checksum)
    directory = DATA / 'legacy'
    directory.mkdir()
    (directory / 'catalog.mdb').write_bytes(header.ljust(64, b'\0') + payload + bytes(8128 - len(payload)))
    (directory / 'wal.log').write_bytes(b'')

def test_json_types():
    execute("CREATE DATABASE test; USE test; CREATE TABLE t (id INT, n DOUBLE, s VARCHAR(20), b BOOLEAN); INSERT INTO t VALUES (1, 1.25, 'hello', TRUE);")
    result = execute('SELECT id, n, s, b, NULL AS z FROM t;', '--database', 'test', '--format', 'json')
    row = json.loads(result.stdout)[0]
    assert row == dict(id=1, n=1.25, s='hello', b=True, z=None), row

def test_repl_error_recovery():
    result = run(stdin='.tables\n.databases\n.exit\n')
    assert result.returncode == 0 and 'No database selected' in result.stderr and 'test' in result.stdout

def test_repl_incomplete_suffix():
    result = run('--database', 'test', stdin='SELECT id FROM t; SELECT\nid FROM t;\n.exit\n')
    assert result.returncode == 0 and not result.stderr and result.stdout.count('1 row(s)') == 2, result

def test_comments_and_eof():
    result = run('--database', 'test', stdin="SELECT id -- ignored ;\nFROM t;\n.exit\n")
    assert result.returncode == 0 and not result.stderr and '1 row(s)' in result.stdout, result
    result = run('--database', 'test', stdin='SELECT id FROM t\n')
    assert result.returncode != 0 and 'Incomplete SQL' in result.stderr
    execute('-- only a comment;\n/* nothing to run */')
    empty = DATA / 'empty.sql'
    empty.write_text('', encoding='utf-8')
    result = run('--file', str(empty))
    assert result.returncode == 0 and not result.stdout, result

def test_legacy_read_and_upgrade():
    legacy_snapshot()
    result = execute('SELECT id FROM t; SHOW INDEXES FROM t;', '--database', 'legacy', '--format', 'json')
    rows = [json.loads(line) for line in result.stdout.splitlines()]
    assert rows[0] == [dict(id=7)] and len(rows[1]) == 2, rows
    execute('INSERT INTO t VALUES (8);', '--database', 'legacy')
    assert (DATA / 'legacy/catalog.mdb').read_bytes()[64:72] == b'MINIDB02'
    result = execute('SELECT id FROM t ORDER BY id;', '--database', 'legacy', '--format', 'json')
    assert json.loads(result.stdout) == [dict(id=7), dict(id=8)]

def test_unicode_directory():
    directory = DATA / '\u6570\u636e\u5e93\u76ee\u5f55'
    execute('CREATE DATABASE sample; USE sample; CREATE TABLE t (id INT); INSERT INTO t VALUES (42);', data=directory)
    result = execute('SELECT id FROM t;', '--database', 'sample', '--format', 'json', data=directory)
    assert json.loads(result.stdout) == [dict(id=42)]

def test_cross_process_lock():
    holder = subprocess.Popen([str(EXE), '--data', str(DATA)], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding='utf-8')
    try:
        # The prompt is flushed by getline's tied stream, and proves the lock is held.
        for _ in range(300):
            char = holder.stdout.read(1)
            if char == '>':
                break
            assert char, 'holder exited before prompt'
        else:
            raise AssertionError('missing REPL prompt')
        result = run('--execute', 'SHOW DATABASES;')
        assert result.returncode != 0 and 'already in use' in result.stderr, result
    finally:
        holder.kill()
        holder.communicate(timeout=10)
    execute('SHOW DATABASES;')

def test_errors_return_nonzero():
    result = run('--database', 'test', '--execute', 'SELECT id FROM t LIMIT 1.2;')
    assert result.returncode == 1
    result = run('--database', 'test', '--execute', 'SELECT id FROM t WHERE NOT id = 1;', '--format', 'json')
    assert result.returncode == 0 and json.loads(result.stdout) == []

checks = [test_json_types, test_repl_error_recovery, test_repl_incomplete_suffix,
          test_comments_and_eof, test_legacy_read_and_upgrade, test_unicode_directory,
          test_cross_process_lock, test_errors_return_nonzero]
failed = 0
for check in checks:
    try:
        check()
        print('[PASS]', check.__name__)
    except Exception as error:
        failed += 1
        print('[FAIL]', check.__name__, str(error))
(HERE / 'results').mkdir(exist_ok=True)
(HERE / 'results/cli-results.json').write_text(
    json.dumps(dict(data=str(DATA), failed=failed, checks=len(checks), calls=RESULTS), ensure_ascii=False, indent=2), encoding='utf-8')
print(f'{len(checks) - failed}/{len(checks)} CLI groups passed')
sys.exit(bool(failed))
