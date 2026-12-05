# MiniDB 使用文档

更新日期：2026-11-27，适用于中文图形化管理、CLI 和 SQL 工作台。无需输入 SQL 的操作教程见 [图形化操作手册](graphical-guide.md)。

## 1. 启动程序

源码目录中的程序位于 `build-release/minidb_cli.exe`、`build-release/minidb_gui.exe`。独立发行目录为 `dist/MiniDB`，可直接运行其中的 `run-cli.cmd`、`run-gui.cmd`；请保留同目录的 DLL 和插件文件夹。

在项目根目录打开 PowerShell，使用一个新的数据目录运行示例：

```powershell
.\build-release\minidb_cli.exe --help
.\build-release\minidb_cli.exe --data .\data-first-run --file .\examples\demo.sql
```

示例会创建 `demo` 数据库及部门、员工表，演示索引、外键、连接、聚合和事务。脚本不能在同一目录重复创建已有数据库。之后连接已有库：

```powershell
.\build-release\minidb_cli.exe --data .\data-first-run --database demo
```

交互输入：

```text
.tables
SELECT * FROM employees LIMIT 10;
.exit
```

SQL 以分号结束，可以分多行输入；点开头的元命令不需要分号。交互中 SQL 或元命令报错后仍可继续输入。

`--data` 默认使用当前工作目录下的 `data`。同一个数据根目录同时只允许一个 Engine/程序实例使用，GUI 和 CLI 请轮流打开；不同数据目录可分别运行。Windows 支持中文数据目录和 UTF-8 SQL 文件路径。

## 2. CLI 参数与导出

| 参数 | 用途 |
|---|---|
| `--data DIR` | 数据根目录 |
| `--database DB` | 启动时选择已有数据库 |
| `--execute SQL`、`-e SQL` | 执行 SQL 后退出 |
| `--file FILE`、`-f FILE` | 执行 UTF-8 SQL 文件后退出 |
| `--format table/csv/json` | 输出格式，默认 table |
| `--help` | 帮助 |

`--execute` 与 `--file` 不能同时使用。批处理遇错停止，之前已经自动提交的语句保留。需要整体回滚时请使用显式事务；空 SQL 文件成功退出。

```powershell
.\build-release\minidb_cli.exe --data .\data-first-run --database demo --execute "SHOW TABLES;"
.\build-release\minidb_cli.exe --data .\data-first-run --database demo --format json --execute "SELECT * FROM employees LIMIT 10;"
.\build-release\minidb_cli.exe --data .\data-first-run --database demo --format csv --execute "SELECT * FROM employees;" > employees.csv
```

JSON 每个结果集输出一行数组，多条 SQL 输出多个独立 JSON 值。数字、布尔值、NULL 保留 JSON 类型，字符串正确转义。列名重复时使用 AS 指定不同名称，方便下游按对象键读取。BIGINT 输出整数，JavaScript 客户端应自行处理超过 2^53 的整数精度。

CSV 有表头，逗号、引号和换行会转义；NULL 显示为 `NULL`，无法与字符串 `'NULL'` 无歧义地区分。

正常退出码为 0，SQL/参数错误通常为 1，其他系统错误为 2。重定向输入时，缺少结束分号的 SQL 返回 1。

| 元命令 | 用途 |
|---|---|
| `.help` | 帮助 |
| `.databases` | 数据库列表 |
| `.use DB` | 选择数据库 |
| `.tables` | 当前库表列表 |
| `.schema TABLE` | 列定义与约束 |
| `.indexes TABLE` | 表索引 |
| `.timer on` / `.timer off` | 耗时显示开关 |
| `.exit` / `.quit` | 退出 |

## 3. 完整 SQL 示例

以下脚本在尚不存在 `shop` 的数据目录中执行，也可保存为 UTF-8 文件并使用 `--file`。

```sql
CREATE DATABASE shop;
USE shop;
CREATE TABLE customers (
    id BIGINT PRIMARY KEY,
    email VARCHAR(120) UNIQUE,
    name VARCHAR(50) NOT NULL
);
CREATE TABLE orders (
    id BIGINT PRIMARY KEY,
    customer_id BIGINT REFERENCES customers(id),
    amount DOUBLE,
    paid BOOLEAN
);
INSERT INTO customers VALUES
    (1, 'alice@example.com', 'Alice'),
    (2, 'bob@example.com', 'Bob');
INSERT INTO orders VALUES
    (100, 1, 99.5, TRUE),
    (101, 1, 20.0, FALSE),
    (102, 2, NULL, FALSE);

SELECT c.name, o.amount, o.paid
FROM customers AS c
INNER JOIN orders AS o ON c.id = o.customer_id
WHERE NOT o.paid = TRUE
ORDER BY o.amount DESC
LIMIT 10 OFFSET 0;

SELECT c.name, COUNT(o.id) AS order_count, SUM(o.amount) AS total
FROM customers AS c
LEFT JOIN orders AS o ON c.id = o.customer_id
GROUP BY c.name
HAVING COUNT(o.id) > 0
ORDER BY total DESC;

CREATE INDEX idx_orders_amount ON orders(amount);
CREATE UNIQUE INDEX idx_customers_name ON customers(name);
SHOW INDEXES FROM orders;

BEGIN;
UPDATE orders SET paid = TRUE WHERE id = 101;
ROLLBACK;
BEGIN;
UPDATE customers SET name = 'Alicia' WHERE id = 1;
COMMIT;
SELECT * FROM customers ORDER BY id;
```

其他操作：

```sql
UPDATE orders SET amount = amount + 5.0 WHERE id = 100;
DELETE FROM orders WHERE id = 102;
DROP INDEX idx_orders_amount ON orders;
```

删除数据库前先选择另一个库；被会话选择的数据库不能删除。删除父表前要先删除引用它的子表；外键也会阻止删除被引用的数据。

## 4. 类型与 SQL 规则

- INT、INTEGER、BIGINT 都使用有符号 64 位整数，整数运算溢出报错。
- DOUBLE、REAL 使用 double，写入整数时可转为 DOUBLE；除法返回 DOUBLE。
- VARCHAR(n) 按 UTF-8 字节计长，常见汉字通常占 3 字节。不写长度的 VARCHAR/TEXT 默认 65535 字节。
- BOOLEAN 使用 TRUE/FALSE，NULL 表示缺失值。
- 字符串使用单引号，内部单引号写两个，例如 `'Alice''s book'`。
- 支持 `--` 行注释和 `/* ... */` 块注释。
- 支持 AND、OR、NOT、IS NULL、IS NOT NULL。NOT 优先级低于比较，高于 AND。
- 表名和列名匹配不区分大小写，建议数据库名统一使用小写。标识符使用英文字母、数字和下划线，不能以数字开头。
- WHERE/HAVING/ON 必须是布尔表达式，NULL 条件不会选中行。
- 升序 NULL 在前，降序 NULL 在后。
- 聚合查询中的非聚合列/表达式必须由 GROUP BY 覆盖。
- COUNT(*) 统计行数，COUNT(列) 忽略 NULL；SUM/AVG/MIN/MAX 忽略 NULL，无有效值时返回 NULL。
- 外键必须引用已有表的主键、唯一列或唯一索引列，两侧类型必须相同。只支持单列外键，不支持级联删除。
- 主键和列级 UNIQUE 的自动索引不能直接删除；用户索引用 `DROP INDEX 名称 ON 表名` 删除。
- SELECT 需要 FROM，别名请显式写 AS。暂不支持 ALTER TABLE、复合键、子查询、窗口函数、视图、触发器和数据库权限。前后端联调见 [HTTP 接入说明](http-api.md)。

## 5. 事务和保存

普通写语句自动提交。BEGIN 开始事务，COMMIT 保存，ROLLBACK 放弃。事务内单条语句失败只恢复该语句前的状态，事务仍有效；可以修正后继续或主动回滚。退出程序时未提交事务不保存。

显式事务内禁止 USE、CREATE DATABASE、DROP DATABASE。通过 C++ API 使用同一 Engine 的多个 Session 时，已提交变更会自动同步；某个 Session 持有显式事务时，其他 Session 访问该库会收到 busy 错误。目前没有 MVCC 或多用户在线服务。

提交先写入 WAL 并请求系统持久化，再更新快照。看到以下提示时：

```text
committed to WAL; checkpoint deferred, check directory permissions/free space
```

表示**本次操作已经提交**，只是快照或日志压缩暂未完成。先检查磁盘空间和目录权限，不要把它当成插入失败而重复写入。排除问题后重新打开或继续提交即可重试 checkpoint。JSON/CSV 模式会把提示写入标准错误流，数据仍写入标准输出。

正常 checkpoint 后 WAL 仅保留最新完整快照；如果 checkpoint 持续失败，WAL 仍会增长，应及时处理。

## 6. Qt GUI

```powershell
.\build-release\minidb_gui.exe --data .\data-first-run
```

默认选择数据目录中的第一个库，下拉框显示实际执行目标。

1. **数据目录、新建数据库**：打开目录、创建并选择数据库，下拉框切库。
2. **新建表**：通过表格添加、移除和调整字段，选择类型、长度、主键、非空、唯一和外键，再保存。
3. **对象树**：双击表直接打开数据；右键查看结构、管理索引或删除对象。
4. **数据页**：新增、编辑弹出类型化表单，支持明确选择 NULL；选中多行可批量删除。失败保留表单输入。
5. **筛选与分页**：多个条件按 AND 组合，支持单列排序，每页 50/100/200 行，导出当前页 CSV。
6. **开始事务、提交、回滚**：图形化操作与 SQL 共用事务和恢复机制。
7. **SQL 工作台**：高级功能，F5 执行选区或全部 SQL；任意查询结果只读，可以导出 CSV。
8. **停止脚本、刷新**：脚本在语句之间停止；后台执行期间禁用冲突操作。切库关闭原数据页。

删除表或库要求再次输入准确名称；约束自动索引不能直接删除。已有表的字段结构修改暂不支持。完整步骤见 [图形化操作手册](graphical-guide.md)。

关闭窗口会等待当前语句结束再退出。单条长查询暂不能立即取消；表数据页按页返回，但表、筛选排序中间结果及 SQL 查询结果仍放在内存中。

## 7. 数据文件、备份与恢复

```text
数据根目录/
  .minidb.lock
  shop/
    catalog.mdb
    wal.log
```

锁由系统句柄管理，程序退出后自动释放；`.minidb.lock` 文件继续存在是正常现象，不用删除。出现 already in use 时先关闭占用相同目录的 MiniDB。

备份前关闭使用该目录的所有 MiniDB，复制整个数据根目录。恢复时也先关闭程序，再使用备份目录启动。不要在写入时分别复制快照和 WAL，不要手工编辑文件。

启动可用有效 WAL 恢复旧、损坏或缺失的快照，不完整日志尾部会清理。完整日志记录校验不匹配会报错，避免静默丢弃提交；此时先保留原目录副本，再从可靠备份恢复。

本版可读旧 MINIDB01 快照，写入后使用 MINIDB02 保存索引所有权。升级前请备份；旧程序不能读新格式，不要混用旧版本。旧版已经丢失的索引定义需根据原 SQL 脚本重新创建。

当前全库快照上限为 1 GiB。本项目用于教学、小型实验；表和查询中间结果驻留内存，每次提交仍写全库。已验证模拟故障与恢复路径，未验证真实断电、设备故障和大规模负载。

## 8. 从源码构建

要求 CMake 3.22+、Ninja、C++17 编译器；GUI 需要 Qt 6 Widgets。Windows 下 Qt 与编译器工具链应匹配。

```powershell
cmake -S . -B build-release -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_CXX_COMPILER="D:/Qt/Tools/mingw1310_64/bin/g++.exe" `
  -DCMAKE_PREFIX_PATH="D:/Qt/6.9.1/mingw_64"
cmake --build build-release --parallel 4
ctest --test-dir build-release --output-on-failure
```

仅构建内核和 CLI 可加 `-DMINIDB_BUILD_GUI=OFF`。新增测试及生成数据集中在 `tests/review`，运行方式见该目录 README。发行程序运行不需要 Python；Python 仅用于 CLI 自动化测试。
