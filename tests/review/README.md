# 独立审查与回归测试

本目录保存可复现的回归测试源码与脚本。运行时生成的数据、结果和构建目录不会提交到仓库。

~~~text
regression.cpp         核心 API 回归，包含图形化接口
cli_regression.py      CLI 与旧快照升级检查
gui_regression.cpp     中文图形化表单、数据和索引完整流程
verify_delivery.py     检查本地构建与发行目录
run.ps1                独立构建入口
data/                  每次运行生成的隔离数据目录
results/               本地生成的检查结果
build/、build-qt/      本地独立构建目录
~~~

在项目根目录执行：

~~~powershell
.\tests\review\run.ps1
.\tests\review\run.ps1 -WithGui -QtRoot "C:\path\to\Qt\6.x\mingw_64" -Compiler "C:\path\to\g++.exe"
~~~

要求 CMake、Ninja 可用；CLI 检查需要 Python。GUI 测试需要 Qt 6 Widgets，并且 Qt 与编译器工具链必须匹配。

同步发行目录后可执行 python tests/review/verify_delivery.py；该检查需要先构建并部署发行程序。

Qt offscreen 检查不替代人工视觉验收。