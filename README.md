# MiniDB

本地前后端联调可启动 HTTP 服务，默认端口为 8790。见 [HTTP 接入说明](docs/http-api.md)。

MiniDB 是一个使用 **C++17** 从零实现的教学型关系型 DBMS，包含独立命令行程序和 Qt 6 桌面 GUI。两种前端共用 `minidb_core`，不依赖 SQLite 或 PostgreSQL。

## 已实现

- 数据库/表/索引 DDL，多行 INSERT、UPDATE、DELETE。
- SELECT、三值逻辑、WHERE、ORDER BY、LIMIT/OFFSET。
- INNER JOIN、LEFT JOIN、GROUP BY、HAVING、COUNT/SUM/AVG/MIN/MAX。
- BIGINT/INT、DOUBLE、VARCHAR(n)、BOOLEAN、NULL。
- NOT NULL、PRIMARY KEY、UNIQUE、FOREIGN KEY，自定义唯一/普通索引。
- 自研递归下降 SQL 解析器、页式快照文件、BufferPool、TableHeap、B+Tree。
- 自动提交、显式事务、回滚、WAL 和启动恢复。
- CLI 交互/单条/脚本模式，表格/CSV/JSON 输出。
- 中文 Qt GUI：可视化建库建表/字段定义、记录增删改、筛选排序分页、结构/索引管理、事务和 CSV 导出；保留高级 SQL 工作台。

## 快速运行

仓库只提交源码与文档，不包含本机的构建目录或发行二进制。安装 CMake 3.22+、Ninja 和 C++17 编译器后，可构建 CLI、内核及测试：

~~~powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DMINIDB_BUILD_GUI=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure
.\build\minidb_cli.exe --data .\data --file .\examples\demo.sql
~~~

图形界面需要 Qt 6 Widgets。请按本机 Qt 安装位置配置并构建，具体命令见下文。
## 从源码构建

要求：CMake 3.22+、Ninja、支持 C++17 的编译器；图形界面需要 Qt 6 Widgets。

### 仅构建内核、CLI 和测试

~~~powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DMINIDB_BUILD_GUI=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure
~~~

### 构建 Qt 图形界面

先设置本机 Qt 6 Widgets 安装目录。若使用 MinGW 版 Qt，编译器应使用与该 Qt 发行版匹配的 MinGW；使用 MSVC 版 Qt 时，应由对应的 MSVC 环境构建。

~~~powershell
$env:QT_ROOT = "C:\Qt\6.x\mingw_64"
$env:CXX_COMPILER = "C:\Qt\Tools\mingw...\bin\g++.exe"
cmake -S . -B build-gui -G Ninja -DCMAKE_BUILD_TYPE=Release -DMINIDB_BUILD_GUI=ON -DCMAKE_PREFIX_PATH="$env:QT_ROOT" -DCMAKE_CXX_COMPILER="$env:CXX_COMPILER"
cmake --build build-gui --parallel
ctest --test-dir build-gui --output-on-failure
~~~

将示例路径替换为本机 Qt 和编译器的实际安装位置。使用 MSVC 时可省略 CMAKE_CXX_COMPILER 参数，并确保 CMake 能找到匹配的 Qt 6 Widgets。

部署 GUI DLL（按本机 Qt 路径调整）：

~~~powershell
$env:PATH = "$env:QT_ROOT\bin;$env:PATH"
windeployqt --release .\build-gui\minidb_gui.exe
~~~

GUI 离屏启动检查：

~~~powershell
$env:QT_QPA_PLATFORM = "offscreen"
.\build-gui\minidb_gui.exe --data .\build-gui\gui-smoke-data --smoke-test
~~~

## CLI 示例

~~~powershell
# 单条或多条 SQL
.\build\minidb_cli.exe --data .\data --execute "CREATE DATABASE demo; USE demo; SHOW TABLES;"

# JSON / CSV
.\build\minidb_cli.exe --data .\data --database demo --format json --execute "SELECT * FROM employees;"
.\build\minidb_cli.exe --data .\data --database demo --format csv --execute "SELECT * FROM employees;"
~~~

交互元命令：.help、.databases、.use DB、.tables、.schema TABLE、.indexes TABLE、.timer on|off、.exit。
## 文档

- `docs/design.md`：模块、文件格式、执行器、索引、事务和限制。
- `docs/user-guide.md`：CLI/GUI 操作及 SQL 示例。
- `docs/graphical-guide.md`：无需输入 SQL 的中文图形化操作教程。
- `docs/testing.md`：测试范围、验证命令和当前结果。
- `tests/review/README.md`：独立回归测试源码与运行说明。
- `docs/fixes-2026-11-26.md`：本次修复、兼容规则和验证结果。
- `examples/demo.sql`：可直接执行的完整示例。

## 当前边界

MiniDB 面向课程设计与内核学习。数据目录由系统文件锁独占，同一 Engine 内的会话同步已提交状态，显式事务期间其他会话访问该库会被拒绝。持久化采用页式全库快照和 after-image WAL，正常 checkpoint 后日志只保留最新快照。表和索引仍主要驻留内存。HTTP 服务面向本机开发联调。内核暂未实现 MVCC、视图、触发器、存储过程、权限和分布式能力。

本版可读取 MINIDB01，写入后使用 MINIDB02；升级前备份数据，不要用旧程序打开新版写入后的目录。详细操作与恢复说明见 `docs/user-guide.md`。
