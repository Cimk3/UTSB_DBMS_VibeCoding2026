# MiniDB 测试说明

2026-11-27 中文图形化版本使用当前源码重新构建，Debug 与 Release CTest 均 **4/4 通过**，发行目录程序哈希、文档 SQL、示例 SQL 及 GUI 启动检查通过。完整测试入口为以下 4 项。

| CTest 项目 | 内容 |
|---|---|
| minidb_tests | 原有 7 个单元/集成用例 |
| minidb_review_tests | 18 组核心回归：原有正确性/恢复检查，以及类型化 CRUD、RID/过期记录、NULL、筛选排序分页、批量删除原子性、事务、元数据和解除选择 |
| minidb_cli_review | 8 组：JSON、REPL、分句、旧格式升级、中文路径、跨进程锁和退出码 |
| minidb_gui_review | 中文图形化完整流程：建库建表、字段排序/移除、外键、表单增删改、错误保留、AND 筛选、NULL/排序/分页、索引管理与保护、事务、持久化、SQL 兼容及安全关闭 |

```powershell
cmake --build build-release --parallel 4
ctest --test-dir build-release --output-on-failure
```

新增测试集中在 `tests/review/`。修复前的探针、旧结果和测试数据放在 baseline，供历史追溯；当前回归使用明确断言。原有测试框架保留在 tests/unit、tests/integration。

另已通过 `tests/review/verify_delivery.py` 检查 Release/发行目录程序哈希一致、使用文档全部 SQL 片段、完整示例 SQL 和发行版 GUI 启动。原始结果在 `tests/review/results`。

独立入口：

```powershell
.\tests\review\run.ps1
.\tests\review\run.ps1 -WithGui
```

Qt 自动化采用 offscreen，截图在 results/gui-create-table.png、gui-records.png、gui-data-page.png。另通过真实 Windows 窗口验证中文首页、创建数据库、建表、打开数据页和记录表单/取消，发现并修正了字段约束列宽。尚未覆盖全部显示器、DPI、文件对话框和长时间操作。

故障注入覆盖快照/WAL 临时文件受阻、快照损坏或缺失、残缺日志尾部、完整日志校验错误，以及后台运行时关闭窗口。真实断电、存储设备故障和生产负载尚未验证。

Python 不可用时不注册 CLI 检查；没有 GUI 目标时不注册 GUI 检查。仅构建内核时预期注册 3 项（有 Python）或 2 项，不应理解为也验证了 GUI。
