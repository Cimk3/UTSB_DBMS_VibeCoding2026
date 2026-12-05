# MiniDB 设计文档

## 1. 目标与架构

MiniDB 的公共内核为 `minidb_core`，`minidb_cli` 和 `minidb_gui` 均通过 `Engine`、`Session` 与 `QueryResult` 使用数据库。GUI 不直接读取数据库文件，CLI 不拥有独立的 SQL 语义。

```text
CLI / Qt GUI
    │ Engine + Session + QueryResult
    ▼
SQL Lexer → Recursive-descent Parser → AST
    ▼
Name binding / expression evaluation / constraint validation
    ▼
Relation operators: scan, join, filter, project, aggregate, sort, limit
    ▼
TableHeap + B+Tree indexes
    ▼
Paged snapshot file + WAL + DiskManager
```

公共 API 位于 `include/minidb/minidb.hpp`。`Session` 保存当前数据库、事务状态和事务前快照；`QueryResult` 返回列名、强类型值、受影响行数、消息和耗时。

## 2. SQL 前端

`src/sql.cpp` 实现：

- 标识符、字符串（两个单引号表示转义）、整数、浮点数、符号和位置跟踪。
- `--` 行注释与 `/* ... */` 块注释。
- 递归下降优先级：OR → AND → NOT → 比较/IS NULL → 加减 → 乘除 → 一元正负号 → 主表达式。
- AST 节点：字面量、列、函数、二元、一元和星号。
- 语句：数据库/表/索引 DDL、DML、查询和事务。

执行前绑定列名并检查表达式类型、聚合上下文、分组和别名，即使空表也会检查非法引用。非限定列名若匹配多个 Join 输入列会报“Ambiguous column”。表达式使用 SQL 三值逻辑：含 NULL 的比较返回 NULL，WHERE/HAVING/ON 仅接受 TRUE。NOT 位于比较与 AND 之间。

## 3. 数据模型与约束

`Value` 保存类型、NULL 标记和值；支持 64 位整数、double、字符串和布尔值。`Table` 保存列定义、行、下一个 RID 和索引。`Row` 使用稳定递增 RID 定位。

每次写语句后进行全库约束校验：

1. 行宽、类型和 VARCHAR 长度在写入时检查。
2. NOT NULL/PRIMARY KEY 禁止 NULL。
3. 列级 UNIQUE、PRIMARY KEY 和自定义 UNIQUE INDEX 检查重复非 NULL 键。
4. FOREIGN KEY 在空表阶段也检查引用表、列、类型及唯一性；写入时检查引用值，删除或更新被引用行会失败。删除空父表或引用所需的唯一索引也受约束依赖保护。
5. 任一校验失败会恢复该语句前的数据库快照，不出现部分写入。

## 4. 存储实现

### 4.1 TableHeap

`TableHeap` 提供 insert/get/update/remove/scan。当前行集合由 `Table` 管理，RID 是索引指向的逻辑行地址。它是教学版堆表抽象，不是生产级空闲页管理器。

### 4.2 页式文件

`DiskManager::write_paged_atomic` 将数据库快照拆为 8 KiB 页：

- 每页 64 字节页头，剩余 8128 字节保存快照负载。
- 页头包含 `MDBP` magic、页号、负载长度、总页数和 FNV-1a 校验。
- 读取时验证页数、页号、长度和校验，损坏会明确报错。
- 写入临时文件后请求系统 flush，再使用 Windows `MoveFileExW` 或 POSIX rename 替换，支持 Windows Unicode 路径。

`BufferPool` 是独立可测的原始页缓存，支持固定容量、LRU 淘汰、pin/unpin、脏页回写和全 pinned 错误。当前全库快照路径不依赖 BufferPool 缓存所有表页。

### 4.3 快照格式

快照以 `MINIDB02` 开头，保留 MINIDB01 读取兼容，按当前小端主机表示写入：

- 数据库名、表数量。
- 每张表的名称、next_rid、列定义、行及所有索引定义。新版索引增加 constraint_owned 标记，不能用名称前缀判断归属。
- 每个值序列化类型、NULL 标记和全部值域。
- 读取器进行边界、类型、行宽、重名和索引列检查，拒绝尾随字节。

这是紧凑的教学型持久化格式；不支持跨平台大端主机直接交换文件。

## 5. B+Tree 与查询

`BPlusTree` 使用可配置阶数，内部节点保存分隔键和子节点，叶节点保存 key → RID 列表及叶间链接。支持：

- 点查、插入、重复键 RID 列表。
- 叶节点/内部节点分裂和根提升。
- 删除叶中 RID/键；允许低于半满，暂不执行合并或旋转。
- 叶链顺序遍历。

主键、唯一列和自定义索引在每次写后同步重建；打开数据库时重建。重建同时建立 RID 到 vector 下标的映射。对字面量类型与索引列相同的简单单表等值条件使用 B+Tree；混合数值类型回退扫描以保证比较一致性。整数之间直接按 int64 比较，整数/DOUBLE 比较显式处理取值边界和小数部分。

查询采用关系中间结构：

1. 基表生成限定列名和行。
2. Nested Loop 实现 INNER/LEFT JOIN。
3. WHERE 过滤。
4. 普通投影，或使用带长度编码的 GROUP BY 键构造分组并聚合，避免字符串分隔符碰撞。
5. HAVING、稳定多键排序、OFFSET/LIMIT。

聚合支持 COUNT、SUM、AVG、MIN、MAX；无 GROUP BY 时生成单一全局分组。COUNT 忽略表达式 NULL，COUNT(*) 统计行。LEFT JOIN 未匹配侧以 NULL 补齐。

## 6. 事务与 WAL

- 单条写语句自动提交。
- BEGIN 保存全库 before-image；事务内语句只修改当前会话内存。
- ROLLBACK 反序列化 before-image。
- 事务内每次写检查约束并重建索引，COMMIT 持久化 after-image。
- 写语句失败只恢复该语句之前的状态，不隐式回滚整个显式事务。

`wal.log` 中每条完整记录为：

```text
8 bytes  "MWAL0001"
8 bytes  payload size
4 bytes  FNV-1a checksum
N bytes  committed database snapshot
```

WAL 追加完成并经系统持久化请求后即为提交点；随后原子替换 catalog 并压缩 WAL，仅保留最新完整记录。checkpoint 失败时返回已提交警告，不能回滚内存并报告普通写入失败。WAL 写入失败时尝试截回原长度；无法可靠恢复时冻结引擎，要求重开恢复。

加载时分别检查 catalog 与 WAL；有效的完整 after-image 可以恢复旧、损坏或缺失的 catalog。截断未完成尾部后才允许新写入；完整记录校验错误明确拒绝打开。全库快照上限 1 GiB；checkpoint 持续失败时日志仍可能增长。已接入系统 flush，但尚无真实断电验证。

## 7. 并发与取消

Engine 持有数据根目录的系统独占文件锁，阻止另一个 Engine/进程同时打开同一目录。Engine 内使用互斥锁及提交版本号同步 Session，防止旧快照覆盖新提交；显式事务持有数据库所有权，其他 Session 访问该库会得到 busy 错误。Session 析构放弃未提交数据并释放所有权，Engine 必须晚于所有 Session 析构。

GUI 使用受管理的工作线程，执行时关闭冲突操作，窗口关闭等待当前语句完成。结果页采用 QAbstractTableModel，共享结果数据，关闭页面释放模型和结果。停止在语句间生效；单条查询内部不可中断。完整结果仍放在内存中。

## 8. 错误处理

### 图形化管理接口

Session 提供 create_table、browse_table、insert_row、update_row、delete_rows、indexes 和 clear_database。TableQuery 按 AND 组合类型化条件并支持单列排序；TablePage 返回总行数、有效偏移、列定义及携带内部 RID 的记录，分页上限 1000 行。更新和删除比对原始记录，拒绝过期数据；批量删除由一次 mutate 操作完成。

SQL 写入与图形化写入统一进入 mutate，复用语句前快照、约束验证、索引重建和 WAL 提交。清除数据库选择在非事务状态释放 users 计数，不修改数据格式。GUI 所有数据库访问通过后台任务完成，主线程只接收 Catalog/表页快照；切库关闭浏览页，SQL 查询结果只读。

解析和运行错误使用 `DbError`，含消息和可选 SQL 字节位置。CLI 在批处理模式返回非零状态，REPL 报错后继续。GUI 在消息面板显示错误并保留已完成结果。非法 SQL、约束违规、类型错误、损坏页/快照均有显式错误。

## 9. 明确限制

- 非生产级：无多用户锁、网络协议、权限、复制和分布式。
- 不支持视图、触发器、存储过程、子查询、窗口函数和完整 SQL 标准。
- 排序、聚合和 Join 中间结果在内存中；B+Tree 删除不合并节点。
- 全库快照/WAL 适合小型教学数据，不适合大数据量或高写入吞吐。
- 不支持事务中的 USE、CREATE DATABASE 或 DROP DATABASE。
