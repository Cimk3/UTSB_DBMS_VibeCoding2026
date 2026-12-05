#include "test.hpp"
#include "minidb/minidb.hpp"

#include <filesystem>
#include <fstream>

using namespace minidb;

namespace {
struct TempDb {
    std::filesystem::path path = std::filesystem::temp_directory_path() / "minidb_engine_integration_test";
    TempDb() { std::filesystem::remove_all(path); }
    ~TempDb() { std::filesystem::remove_all(path); }
};
}

TEST_CASE(engine_end_to_end) {
    TempDb temp;
    Engine engine(temp.path); Session session(engine);
    session.execute("CREATE DATABASE school");
    EXPECT(engine.list_databases().size() == 1);
    session.execute("USE school");
    session.execute("CREATE TABLE users (id BIGINT PRIMARY KEY, email VARCHAR(80) UNIQUE, name VARCHAR(30) NOT NULL, active BOOLEAN)");
    session.execute("CREATE TABLE posts (id INT PRIMARY KEY, user_id BIGINT REFERENCES users(id), title VARCHAR(100))");
    session.execute("INSERT INTO users VALUES (1, 'a@test', 'Alice', TRUE), (2, 'b@test', 'Bob', FALSE), (3, 'c@test', 'Cara', TRUE)");
    session.execute("INSERT INTO posts VALUES (10, 1, 'Database'), (11, 1, 'C++'), (12, 2, 'GUI')");
    auto result = session.execute("SELECT name FROM users WHERE id = 1");
    EXPECT(result.rows.size() == 1 && result.rows[0][0].to_string() == "Alice");
    result = session.execute("SELECT name FROM users WHERE id >= 1 ORDER BY name DESC LIMIT 2");
    EXPECT(result.rows.size() == 2 && result.rows[0][0].to_string() == "Cara");
    result = session.execute("SELECT u.name, p.title FROM users AS u INNER JOIN posts AS p ON u.id = p.user_id WHERE p.id = 11");
    EXPECT(result.rows.size() == 1 && result.rows[0][0].to_string() == "Alice" && result.rows[0][1].to_string() == "C++");
    result = session.execute("SELECT u.name, COUNT(p.id) FROM users AS u LEFT JOIN posts AS p ON u.id = p.user_id GROUP BY u.name HAVING COUNT(p.id) >= 0 ORDER BY u.name");
    EXPECT(result.rows.size() == 3);
    session.execute("UPDATE users SET name = 'Alicia' WHERE id = 1");
    EXPECT(session.execute("SELECT name FROM users WHERE id = 1").rows[0][0].to_string() == "Alicia");
    session.execute("CREATE INDEX idx_users_name ON users(name)");
    EXPECT(session.execute("SHOW INDEXES FROM users").rows.size() == 3);
    session.execute("BEGIN");
    session.execute("DELETE FROM users WHERE id = 3");
    EXPECT(session.execute("SELECT COUNT(*) FROM users").rows[0][0].integer == 2);
    session.execute("ROLLBACK");
    EXPECT(session.execute("SELECT COUNT(*) FROM users").rows[0][0].integer == 3);
    session.execute("BEGIN"); session.execute("UPDATE users SET active = FALSE WHERE id = 3"); session.execute("COMMIT");
    bool unique_failed = false;
    try { session.execute("INSERT INTO users VALUES (4, 'a@test', 'Duplicate', TRUE)"); } catch (const DbError&) { unique_failed = true; }
    EXPECT(unique_failed);
    bool fk_failed = false;
    try { session.execute("INSERT INTO posts VALUES (13, 999, 'Orphan')"); } catch (const DbError&) { fk_failed = true; }
    EXPECT(fk_failed);
    Session reopened(engine); reopened.execute("USE school");
    EXPECT(reopened.execute("SELECT name FROM users WHERE id = 1").rows[0][0].to_string() == "Alicia");
    EXPECT(reopened.execute("SELECT active FROM users WHERE id = 3").rows[0][0].boolean == false);
}

TEST_CASE(engine_wal_recovers_latest_commit) {
    TempDb temp;
    Engine engine(temp.path); Session session(engine);
    session.execute("CREATE DATABASE recovery"); session.execute("USE recovery");
    session.execute("CREATE TABLE items (id INT PRIMARY KEY, value VARCHAR(20))");
    session.execute("INSERT INTO items VALUES (1, 'old')");
    const auto catalog = temp.path / "recovery" / "catalog.mdb";
    const auto backup = temp.path / "recovery" / "catalog.old";
    std::filesystem::copy_file(catalog, backup);
    session.execute("UPDATE items SET value = 'committed' WHERE id = 1");
    std::filesystem::remove(catalog);
    std::filesystem::copy_file(backup, catalog);
    Session recovered(engine); recovered.execute("USE recovery");
    EXPECT(recovered.execute("SELECT value FROM items WHERE id = 1").rows[0][0].to_string() == "committed");
    {
        std::ofstream partial(temp.path / "recovery" / "wal.log", std::ios::binary | std::ios::app);
        const char incomplete[11] = {'M','W','A','L','0','0','0','1','x','x','x'};
        partial.write(incomplete, sizeof(incomplete));
    }
    Session partial_tail(engine); partial_tail.execute("USE recovery");
    EXPECT(partial_tail.execute("SELECT value FROM items WHERE id = 1").rows[0][0].to_string() == "committed");
}

TEST_CASE(engine_null_and_error_paths) {
    TempDb temp;
    Engine engine(temp.path); Session session(engine);
    session.execute("CREATE DATABASE test"); session.execute("USE test");
    session.execute("CREATE TABLE t (id INT PRIMARY KEY, n DOUBLE, s VARCHAR(5))");
    session.execute("INSERT INTO t VALUES (1, NULL, 'x'), (2, 2.5, NULL)");
    EXPECT(session.execute("SELECT COUNT(n) FROM t").rows[0][0].integer == 1);
    EXPECT(session.execute("SELECT AVG(n) FROM t").rows[0][0].floating == 2.5);
    EXPECT(session.execute("SELECT id FROM t WHERE n IS NULL").rows.size() == 1);
    bool syntax_failed = false;
    try { session.execute("SELEC broken"); } catch (const DbError&) { syntax_failed = true; }
    EXPECT(syntax_failed);
    bool type_failed = false;
    try { session.execute("INSERT INTO t VALUES (3, 'wrong', 'ok')"); } catch (const DbError&) { type_failed = true; }
    EXPECT(type_failed);
}

TEST_CASE(engine_custom_unique_index) {
    TempDb temp;
    Engine engine(temp.path); Session session(engine);
    session.execute("CREATE DATABASE indexes"); session.execute("USE indexes");
    session.execute("CREATE TABLE entries (id INT PRIMARY KEY, code VARCHAR(10))");
    session.execute("INSERT INTO entries VALUES (1, 'A'), (2, 'A')");
    bool create_failed = false;
    try { session.execute("CREATE UNIQUE INDEX idx_code ON entries(code)"); } catch (const DbError&) { create_failed = true; }
    EXPECT(create_failed);
    EXPECT(session.execute("SHOW INDEXES FROM entries").rows.size() == 1);
    session.execute("DELETE FROM entries WHERE id = 2");
    session.execute("CREATE UNIQUE INDEX idx_code ON entries(code)");
    bool insert_failed = false;
    try { session.execute("INSERT INTO entries VALUES (3, 'A')"); } catch (const DbError&) { insert_failed = true; }
    EXPECT(insert_failed);
    EXPECT(session.execute("SELECT COUNT(*) FROM entries").rows[0][0].integer == 1);
}

namespace testfw { void run_engine_tests() {} }
