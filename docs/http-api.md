# MiniDB 本地 HTTP 接入

仓库只包含源码，没有 dist 发布目录。先在项目根目录配置并构建 HTTP 服务，再启动服务。构建需要 CMake、Ninja、C++17 编译器和 Qt 6 Network：

~~~powershell
$env:QT_ROOT = "C:\path\to\Qt\6.x\mingw_64"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DMINIDB_BUILD_GUI=OFF -DMINIDB_BUILD_SERVER=ON -DCMAKE_PREFIX_PATH="$env:QT_ROOT"
cmake --build build --target minidb_server
$env:PATH = "$env:QT_ROOT\bin;$env:PATH"
.\build\minidb_server.exe --data .\data-http --port 8790
~~~

将 QT_ROOT 替换为本机 Qt 6 Network 的安装前缀，并确保编译器工具链与该 Qt 发行版匹配。若使用 MinGW，还要将对应的 MinGW bin 目录加入 PATH。服务进程会持续占用当前终端；在另一个终端检查健康状态：

~~~powershell
Invoke-RestMethod http://127.0.0.1:8790/health
~~~

服务默认监听 127.0.0.1:8790。启动时会显示本次运行的 Bearer token。需要固定开发令牌时，在启动服务的终端设置 MINIDB_TOKEN 环境变量。端口和数据目录可以替换。同一数据目录由一个进程独占，切换到桌面端或 CLI 前先停止服务。

## 联调方式

业务前端调用自己的后端接口，由后端保存令牌并向 MiniDB 发送请求。后端应根据业务操作构造 SQL，切勿把任意用户输入当作 SQL 转发。MiniDB 的 HTTP 接口适用于本机开发。它允许持令牌者执行写入和 DDL，也不兼容 MySQL 或 PostgreSQL 驱动。

浏览器直接调试时，为服务指定前端页面的确切 Origin，例如：

```powershell
.\build\minidb_server.exe --data .\data-http --port 8790 --origin http://localhost:5173
```

从该开发页面的控制台执行。示例在每次调试时手动输入令牌。

```javascript
const token = prompt("输入 MiniDB 控制台显示的 Bearer token");
async function minidb(sql, database) {
  const response = await fetch("http://127.0.0.1:8790/v1/sql", {
    method: "POST",
    headers: {
      "Content-Type": "application/json",
      Authorization: "Bearer " + token,
    },
    body: JSON.stringify({ database, sql }),
  });
  const reply = await response.json();
  if (!response.ok) throw new Error(reply.error);
  return reply.results;
}

// 在全新的数据目录中执行一次
await minidb("CREATE DATABASE demo; USE demo; CREATE TABLE students (id BIGINT PRIMARY KEY, name VARCHAR(80)); INSERT INTO students VALUES (1, '张三');");
const [result] = await minidb("SELECT id, name FROM students;", "demo");
console.table(result.rows.map(row =>
  Object.fromEntries(result.columns.map((column, i) => [column, row[i]]))
));
```

使用后端代理时通常无须启用 Origin。地址中的 localhost 和 127.0.0.1 在浏览器中属于不同 Origin，需与页面地址一致。

## 接口约定

| 接口 | 说明 |
|---|---|
| GET /health | 返回 {"status":"ok"}，无需令牌 |
| POST /v1/sql | 携带 Authorization 和 JSON 请求体，sql 必填，database 可选 |

每次请求独立创建 Session，可执行 1 至 64 条 SQL，请求体上限 256 KiB。返回 results 数组，每条包含 columns、rows、affectedRows、message 和 elapsedMs。行按列位置返回，以保留重复列名。BIGINT 用十进制字符串返回，避免 JavaScript 精度损失。DOUBLE、BOOLEAN、NULL 保持 JSON 类型。

SQL 错误返回 HTTP 422，其中包含 error、position、completedStatements 和 transactionRolledBack。语句按顺序执行，出错前已自动提交的语句仍有效。显式事务须在同一 HTTP 请求中开始并提交或回滚，遇错或请求结束时未提交的事务会回滚。请求身份错误返回 401，Origin 不匹配返回 403。

从源码构建需要 Qt 6 Network，与桌面版使用同一 Qt 安装。只构建 CLI 时可使用 -DMINIDB_BUILD_SERVER=OFF。
