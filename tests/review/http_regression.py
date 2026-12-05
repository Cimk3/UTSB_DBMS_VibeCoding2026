"""Exercise packaged HTTP behavior over loopback using an isolated data directory."""
import http.client
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
TOKEN = "minidb-test-token"
ORIGIN = "http://localhost:5173"


def check(port):
    def request(method, path, body=None, headers=None):
        connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        try:
            connection.request(method, path, body, headers or {})
            response = connection.getresponse()
            data = response.read()
            return response.status, dict(response.getheaders()), json.loads(data) if data else None
        finally:
            connection.close()

    def sql(statement, database=None, **headers):
        payload = {"sql": statement}
        if database is not None:
            payload["database"] = database
        return request("POST", "/v1/sql", json.dumps(payload), {
            "Content-Type": "application/json", "Authorization": "Bearer " + TOKEN, **headers,
        })

    assert request("GET", "/health")[2] == {"status": "ok"}
    assert request("GET", "/missing")[0] == 404
    assert request("POST", "/v1/sql")[0] == 401
    assert request("GET", "/health", headers={"Host": "other.test"})[0] == 403
    assert sql("SHOW DATABASES;", Origin="http://localhost:3000")[0] == 403
    status, headers, _ = request("OPTIONS", "/v1/sql", headers={"Origin": ORIGIN})
    assert status == 204 and headers["Access-Control-Allow-Origin"] == ORIGIN
    assert "Authorization" in headers["Access-Control-Allow-Headers"]
    assert sql("SHOW TABLES;", "demo; DROP DATABASE demo")[0] == 400
    assert request("POST", "/v1/sql", "x" * (256 * 1024 + 1))[0] == 413
    assert sql("CREATE DATABASE demo; USE demo; CREATE TABLE t (id BIGINT PRIMARY KEY, name VARCHAR(60), flag BOOLEAN, n DOUBLE, note VARCHAR(60));")[0] == 200
    assert sql("INSERT INTO t VALUES (9007199254740993, '张三''s', TRUE, 1.25, NULL);", "demo")[0] == 200
    status, headers, reply = sql("SELECT id, name, flag, n, note FROM t;", "demo", Origin=ORIGIN)
    assert status == 200 and headers["Access-Control-Allow-Origin"] == ORIGIN
    assert reply["results"][0]["rows"] == [["9007199254740993", "张三's", True, 1.25, None]]
    assert sql("SHOW TABLES;")[0] == 422
    status, _, reply = sql("BEGIN; DELETE FROM t; SELECT absent FROM t;", "demo")
    assert status == 422 and reply["completedStatements"] == 2 and reply["transactionRolledBack"]
    assert sql("BEGIN; DELETE FROM t;", "demo")[2]["transactionRolledBack"]
    assert sql("SELECT COUNT(*) FROM t;", "demo")[2]["results"][0]["rows"] == [["1"]]
    assert sql("BEGIN; UPDATE t SET n = 2.5; COMMIT;", "demo")[0] == 200
    assert sql("SELECT n FROM t;", "demo")[2]["results"][0]["rows"] == [[2.5]]


if __name__ == "__main__":
    tests_data = HERE / "data"
    tests_data.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="http-", dir=tests_data) as data:
        proc = subprocess.Popen(
            [sys.argv[1], "--port", "0", "--origin", ORIGIN, "--data", data],
            env={**os.environ, "MINIDB_TOKEN": TOKEN},
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            line = proc.stdout.readline().strip()
            match = re.fullmatch(r"MiniDB HTTP http://127\.0\.0\.1:(\d+)", line)
            assert match, line
            check(int(match[1]))
        finally:
            proc.kill()
            proc.communicate(timeout=5)
    print("HTTP health, authorization, CORS, SQL read/write, session isolation and transaction checks passed")
