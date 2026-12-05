#include "schema_dialogs.hpp"
#include "data_page.hpp"
#include <atomic>
#include <thread>

namespace minidb_gui {
class SqlHighlighter final : public QSyntaxHighlighter {
public:
    explicit SqlHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {}
    void highlightBlock(const QString& text) override {
        QTextCharFormat keyword; keyword.setForeground(QColor(0, 82, 155)); keyword.setFontWeight(QFont::Bold);
        QRegularExpression re("\\b(SELECT|FROM|WHERE|CREATE|DROP|TABLE|DATABASE|INSERT|INTO|VALUES|UPDATE|SET|DELETE|BEGIN|COMMIT|ROLLBACK|JOIN|LEFT|INNER|ON|GROUP|BY|HAVING|ORDER|LIMIT|OFFSET|AS|AND|OR|NOT|NULL|IS|PRIMARY|KEY|UNIQUE|REFERENCES|TRUE|FALSE|SHOW|USE|COUNT|SUM|AVG|MIN|MAX)\\b", QRegularExpression::CaseInsensitiveOption);
        auto matches = re.globalMatch(text); while (matches.hasNext()) { const auto m = matches.next(); setFormat(m.capturedStart(), m.capturedLength(), keyword); }
        QTextCharFormat literal; literal.setForeground(QColor(155, 70, 15)); matches = QRegularExpression("'([^']|'')*'").globalMatch(text);
        while (matches.hasNext()) { const auto m = matches.next(); setFormat(m.capturedStart(), m.capturedLength(), literal); }
        const int comment = text.indexOf("--"); if (comment >= 0) { QTextCharFormat style; style.setForeground(QColor(80, 130, 90)); setFormat(comment, text.size() - comment, style); }
    }
};
struct TaskOutput {
    Catalog catalog;
    std::vector<minidb::QueryResult> results;
    std::optional<minidb::TablePage> page;
    QString message;
};

class MainWindow final : public QMainWindow {
public:
    explicit MainWindow(QString root) {
        setObjectName("mainWindow"); setWindowTitle(QStringLiteral("MiniDB · 数据库管理")); resize(1280, 820);
        build_ui(); open_engine(root);
    }
    ~MainWindow() override { cancel_ = true; if (worker_.joinable()) worker_.join(); }
protected:
    void closeEvent(QCloseEvent* event) override {
        if (running_) { closing_ = true; cancel_ = true; event->ignore(); status_->setText(QStringLiteral("正在完成当前操作，随后关闭…")); }
        else QMainWindow::closeEvent(event);
    }
private:
    std::unique_ptr<minidb::Engine> engine_;
    std::unique_ptr<minidb::Session> session_;
    Catalog catalog_;
    std::thread worker_;
    std::atomic_bool cancel_{false};
    bool running_{false}, closing_{false};
    QToolBar* toolbar_;
    QAction *stop_, *new_table_, *begin_, *commit_, *rollback_;
    QComboBox* databases_;
    QTreeWidget* tree_;
    QTabWidget *workspace_, *sql_results_;
    QWidget *home_, *sql_workbench_;
    QPlainTextEdit *editor_, *messages_;
    QLabel* status_;

    void build_ui() {
        toolbar_ = addToolBar(QStringLiteral("数据库操作")); toolbar_->setMovable(false);
        auto action = [&](QString text, QString id, std::function<void()> fn) { auto* a = toolbar_->addAction(text); a->setObjectName(id); connect(a, &QAction::triggered, this, fn); return a; };
        action(QStringLiteral("数据目录"), "chooseDirectory", [this] { const auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择数据目录"), catalog_.root); if (!path.isEmpty()) open_engine(path); });
        action(QStringLiteral("新建数据库"), "newDatabase", [this] { create_database(); });
        databases_ = new QComboBox(this); databases_->setObjectName("databaseSelector"); databases_->setMinimumWidth(160); toolbar_->addWidget(databases_);
        connect(databases_, &QComboBox::currentTextChanged, this, [this](const QString& value) { if (!running_ && !value.isEmpty()) use_database(utf8(value)); });
        new_table_ = action(QStringLiteral("新建表"), "newTable", [this] { create_table(); });
        action(QStringLiteral("刷新"), "refreshCatalog", [this] { run_task(QStringLiteral("刷新对象"), [](TaskOutput&) {}, {}, true); });
        toolbar_->addSeparator();
        begin_ = action(QStringLiteral("开始事务"), "beginTransaction", [this] { transaction("BEGIN"); });
        commit_ = action(QStringLiteral("提交"), "commitTransaction", [this] { transaction("COMMIT"); });
        rollback_ = action(QStringLiteral("回滚"), "rollbackTransaction", [this] { transaction("ROLLBACK"); });
        toolbar_->addSeparator();
        action(QStringLiteral("SQL 工作台"), "showSql", [this] { workspace_->setCurrentWidget(sql_workbench_); });
        stop_ = action(QStringLiteral("停止脚本"), "stopScript", [this] { cancel_ = true; log(QStringLiteral("已请求停止；当前语句完成后停止后续语句。")); });

        auto* outer = new QSplitter(Qt::Horizontal, this); tree_ = new QTreeWidget(outer); tree_->setObjectName("objectTree"); tree_->setHeaderLabel(QStringLiteral("数据库对象")); tree_->setMinimumWidth(240); tree_->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(tree_, &QTreeWidget::customContextMenuRequested, this, [this](QPoint point) { context_menu(point); });
        connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int) {
            const auto kind = item->data(0, Qt::UserRole).toString();
            if (kind == "table") open_table(utf8(item->data(0, Qt::UserRole + 1).toString()));
            else if (kind == "database") use_database(utf8(item->data(0, Qt::UserRole + 1).toString()));
        });
        auto* right = new QSplitter(Qt::Vertical, outer); workspace_ = new QTabWidget(right); workspace_->setObjectName("workspace"); workspace_->setTabsClosable(true);
        home_ = new QWidget(workspace_); auto* home_layout = new QVBoxLayout(home_); home_layout->setContentsMargins(36, 32, 36, 32);
        auto* title = new QLabel(QStringLiteral("开始管理你的数据库"), home_); QFont font = title->font(); font.setPointSize(22); title->setFont(font); home_layout->addWidget(title);
        auto* intro = new QLabel(QStringLiteral("1. 新建或选择数据库\n2. 新建表并定义字段\n3. 双击左侧表名，浏览、新增、编辑或删除记录\n\n右键对象可查看结构、管理索引或删除对象。常用操作无需输入 SQL。"), home_); intro->setWordWrap(true); home_layout->addWidget(intro);
        auto* home_buttons = new QHBoxLayout;
        for (const auto& item : {qMakePair(QStringLiteral("新建数据库"), 0), qMakePair(QStringLiteral("新建表"), 1), qMakePair(QStringLiteral("打开 SQL 工作台"), 2)}) {
            auto* b = new QPushButton(item.first, home_); home_buttons->addWidget(b); connect(b, &QPushButton::clicked, this, [this, n = item.second] { if (n == 0) create_database(); else if (n == 1) create_table(); else workspace_->setCurrentWidget(sql_workbench_); });
        }
        home_layout->addLayout(home_buttons); home_layout->addStretch(); workspace_->addTab(home_, QStringLiteral("开始"));
        sql_workbench_ = new QWidget(workspace_); auto* sql_layout = new QVBoxLayout(sql_workbench_); auto* sql_bar = new QHBoxLayout;
        auto* execute = new QPushButton(QStringLiteral("执行 SQL（F5）"), sql_workbench_); execute->setObjectName("executeSql"); sql_bar->addWidget(execute); sql_bar->addWidget(new QLabel(QStringLiteral("有选区时仅执行选区；查询结果只读。"), sql_workbench_)); sql_bar->addStretch(); sql_layout->addLayout(sql_bar);
        editor_ = new QPlainTextEdit(sql_workbench_); editor_->setObjectName("sqlEditor"); editor_->setPlaceholderText(QStringLiteral("高级查询可在这里输入 SQL。建表和数据编辑请使用图形界面。")); new SqlHighlighter(editor_->document()); sql_layout->addWidget(editor_, 1);
        sql_results_ = new QTabWidget(sql_workbench_); sql_results_->setObjectName("sqlResults"); sql_results_->setTabsClosable(true); sql_layout->addWidget(sql_results_, 1);
        connect(sql_results_, &QTabWidget::tabCloseRequested, this, [this](int index) { auto* w = sql_results_->widget(index); sql_results_->removeTab(index); w->deleteLater(); });
        connect(execute, &QPushButton::clicked, this, [this] { execute_sql(); }); auto* shortcut = new QShortcut(QKeySequence("F5"), this); connect(shortcut, &QShortcut::activated, this, [this] { execute_sql(); });
        workspace_->addTab(sql_workbench_, QStringLiteral("SQL 工作台"));
        for (int i = 0; i < 2; ++i) { workspace_->tabBar()->setTabButton(i, QTabBar::RightSide, nullptr); workspace_->tabBar()->setTabButton(i, QTabBar::LeftSide, nullptr); }
        workspace_->setCurrentWidget(home_);
        connect(workspace_, &QTabWidget::tabCloseRequested, this, [this](int index) { if (index < 2 || running_) return; auto* w = workspace_->widget(index); workspace_->removeTab(index); w->deleteLater(); });
        connect(workspace_, &QTabWidget::currentChanged, this, [this] { auto* page = dynamic_cast<DataPage*>(workspace_->currentWidget()); if (page && page->stale() && !running_) refresh_page(page); });
        messages_ = new QPlainTextEdit(right); messages_->setObjectName("operationMessages"); messages_->setReadOnly(true); messages_->setMaximumBlockCount(1000); messages_->setMaximumHeight(150);
        outer->setStretchFactor(1, 1); right->setStretchFactor(0, 1); setCentralWidget(outer);
        status_ = new QLabel(this); status_->setObjectName("operationStatus"); statusBar()->addWidget(status_, 1);
        auto* quit = menuBar()->addMenu(QStringLiteral("文件"))->addAction(QStringLiteral("退出")); connect(quit, &QAction::triggered, this, &QMainWindow::close);
        auto* about = menuBar()->addMenu(QStringLiteral("帮助"))->addAction(QStringLiteral("关于 MiniDB")); connect(about, &QAction::triggered, this, [this] { QMessageBox::about(this, QStringLiteral("MiniDB"), QStringLiteral("教学型关系数据库\n图形化管理与 SQL 工作台共用同一内核。\n已有表的字段结构修改暂不支持。")); });
        set_busy(false);
    }

    Catalog collect_catalog() {
        Catalog catalog;
        if (!engine_ || !session_) return catalog;
        catalog.root = q(engine_->data_root().u8string()); catalog.databases = engine_->list_databases(); catalog.current = session_->current_database(); catalog.transaction = session_->in_transaction();
        if (!catalog.current.empty()) for (const auto& table : session_->tables()) catalog.tables.push_back({table, session_->describe(table), session_->indexes(table)});
        return catalog;
    }
    void set_busy(bool busy) {
        running_ = busy; setProperty("busy", busy);
        for (auto* a : toolbar_->actions()) a->setEnabled(!busy);
        stop_->setEnabled(busy); databases_->setEnabled(!busy); workspace_->setEnabled(!busy); tree_->setEnabled(!busy);
        for (auto* dialog : findChildren<QDialog*>()) if (auto* form = dynamic_cast<FormDialog*>(dialog)) form->set_busy(busy);
        if (!busy) { new_table_->setEnabled(!catalog_.current.empty()); begin_->setEnabled(!catalog_.current.empty() && !catalog_.transaction); commit_->setEnabled(catalog_.transaction); rollback_->setEnabled(catalog_.transaction); }
    }
    bool run_task(QString label, std::function<void(TaskOutput&)> operation,
                  std::function<void(const TaskOutput&, const QString&)> done = {}, bool reload = false) {
        if (running_ || closing_) return false;
        if (worker_.joinable()) worker_.join();
        set_busy(true); cancel_ = false; status_->setText(label + QStringLiteral("…"));
        QPointer<MainWindow> self(this);
        worker_ = std::thread([this, self, label, operation = std::move(operation), done = std::move(done), reload]() mutable {
            TaskOutput output; QString error;
            try { operation(output); } catch (const std::exception& e) { error = friendly_error(q(e.what())); }
            try { output.catalog = collect_catalog(); } catch (const std::exception& e) { error += "\n" + friendly_error(q(e.what())); }
            QMetaObject::invokeMethod(this, [self, output = std::move(output), error, label, done = std::move(done), reload]() mutable {
                if (!self) return;
                if (self->worker_.joinable()) self->worker_.join();
                self->apply_catalog(output.catalog);
                self->set_busy(false);
                for (auto& result : output.results) {
                    if (result.message.find("committed to WAL") != std::string::npos) self->log(QStringLiteral("已提交，但快照暂未更新，请检查磁盘空间和目录权限。\n") + q(result.message));
                }
                self->log(error.isEmpty() ? (output.message.isEmpty() ? label + QStringLiteral("完成") : output.message) : error);
                self->status_->setText(self->catalog_.current.empty() ? QStringLiteral("未选择数据库") : QStringLiteral("当前库：") + q(self->catalog_.current) + (self->catalog_.transaction ? QStringLiteral(" · 事务进行中") : QStringLiteral(" · 就绪")));
                const bool changed = reload && (error.isEmpty() || !output.results.empty());
                if (changed) for (int i = 2; i < self->workspace_->count(); ++i) if (auto* page = dynamic_cast<DataPage*>(self->workspace_->widget(i))) page->mark_stale();
                if (done) done(output, error);
                if (self->closing_) { self->close(); return; }
                if (changed && !self->running_) if (auto* page = dynamic_cast<DataPage*>(self->workspace_->currentWidget())) self->refresh_page(page);
            }, Qt::QueuedConnection);
        });
        return true;
    }
    void apply_catalog(const Catalog& catalog) {
        const bool switched = catalog_.root != catalog.root || catalog_.current != catalog.current;
        catalog_ = catalog;
        for (int i = workspace_->count() - 1; i >= 2; --i) if (auto* page = dynamic_cast<DataPage*>(workspace_->widget(i))) {
            bool exists = false; for (const auto& table : catalog_.tables) exists = exists || table.name == page->meta().name;
            if (switched || !exists) { workspace_->removeTab(i); page->deleteLater(); }
        }
        QSignalBlocker blocker(databases_); databases_->clear(); for (const auto& database : catalog_.databases) databases_->addItem(q(database)); databases_->setCurrentIndex(databases_->findText(q(catalog_.current)));
        tree_->clear();
        for (const auto& database : catalog_.databases) {
            auto* db = new QTreeWidgetItem(tree_, {q(database)}); db->setData(0, Qt::UserRole, "database"); db->setData(0, Qt::UserRole + 1, q(database));
            if (database != catalog_.current) continue;
            for (const auto& table : catalog_.tables) {
                auto* node = new QTreeWidgetItem(db, {q(table.name)}); node->setData(0, Qt::UserRole, "table"); node->setData(0, Qt::UserRole + 1, q(table.name));
                for (const auto& c : table.columns) new QTreeWidgetItem(node, {q(c.name) + " · " + type_name(c.type) + (c.primary_key ? QStringLiteral(" · 主键") : "")});
                for (const auto& index : table.indexes) new QTreeWidgetItem(node, {QStringLiteral("索引：") + q(index.name)});
            }
            db->setExpanded(true);
        }
    }
    std::optional<TableMeta> table_meta(const std::string& name) const { for (const auto& t : catalog_.tables) if (t.name == name) return t; return std::nullopt; }
    void require_context(const std::string& database) { if (!session_ || session_->current_database() != database) throw minidb::DbError("Database selection changed; reopen the form"); }
    void open_engine(const QString& path) {
        run_task(QStringLiteral("打开数据目录"), [this, path](TaskOutput&) {
            if (session_ && session_->in_transaction()) throw minidb::DbError("Commit or rollback the transaction before changing directory");
            if (engine_ && std::filesystem::weakly_canonical(std::filesystem::u8path(utf8(path))) == engine_->data_root()) return;
            auto engine = std::make_unique<minidb::Engine>(std::filesystem::u8path(utf8(path))); auto session = std::make_unique<minidb::Session>(*engine);
            const auto databases = engine->list_databases(); if (!databases.empty()) session->execute("USE " + databases.front());
            session_.reset(); engine_ = std::move(engine); session_ = std::move(session);
        });
    }
    void use_database(std::string name, std::function<void()> after = {}) {
        if (name == catalog_.current) { if (after) after(); return; }
        run_task(QStringLiteral("选择数据库"), [this, name](TaskOutput&) { if (!session_) throw minidb::DbError("No data directory open"); session_->execute("USE " + name); },
            [after](const TaskOutput&, const QString& error) { if (error.isEmpty() && after) after(); });
    }
    template<class Dialog> void finish_form(QPointer<Dialog> dialog, const QString& error, bool close = true) {
        if (!dialog) return; dialog->set_busy(false); if (!error.isEmpty()) dialog->show_error(error); else if (close) dialog->accept(); else dialog->show_error({});
    }
    void create_database() {
        if (running_ || catalog_.root.isEmpty()) { log(QStringLiteral("请先打开可用的数据目录。")); return; }
        auto* dialog = new NameDialog(QStringLiteral("新建数据库"), QStringLiteral("填写数据库名称，例如 school。"), {}, this); QPointer<NameDialog> guard(dialog);
        dialog->on_save = [this, guard](const QString& value) {
            guard->set_busy(true); const auto name = utf8(value);
            run_task(QStringLiteral("新建数据库"), [this, name](TaskOutput&) {
                if (session_->in_transaction()) throw minidb::DbError("CREATE DATABASE is not allowed inside a transaction");
                engine_->create_database(name); session_->execute("USE " + name);
            }, [this, guard](const TaskOutput&, const QString& error) { finish_form(guard, error); });
        }; dialog->open();
    }
    void create_table() {
        if (running_ || catalog_.current.empty()) { log(QStringLiteral("请先选择数据库，再新建表。")); return; }
        auto* dialog = new CreateTableDialog(catalog_.tables, this); QPointer<CreateTableDialog> guard(dialog); const auto database = catalog_.current;
        dialog->on_save = [this, guard, database](std::string name, std::vector<minidb::Column> columns) {
            guard->set_busy(true);
            run_task(QStringLiteral("新建表"), [this, database, name, columns](TaskOutput& out) { require_context(database); out.results.push_back(session_->create_table(name, columns)); },
                [this, guard, name](const TaskOutput&, const QString& error) { finish_form(guard, error); if (error.isEmpty()) open_table(name); }, true);
        }; dialog->open();
    }
    void open_table(const std::string& name) {
        if (running_) return;
        const auto meta = table_meta(name); if (!meta) return;
        for (int i = 2; i < workspace_->count(); ++i) if (auto* page = dynamic_cast<DataPage*>(workspace_->widget(i)); page && page->meta().name == name) { workspace_->setCurrentIndex(i); if (page->stale() && !running_) refresh_page(page); return; }
        auto* page = new DataPage(*meta, workspace_); QPointer<DataPage> guard(page);
        page->on_refresh = [this, guard] { if (guard) refresh_page(guard); };
        page->on_add = [this, guard] { if (guard) edit_record(guard, false); };
        page->on_edit = [this, guard] { if (guard) edit_record(guard, true); };
        page->on_delete = [this, guard] { if (guard) delete_records(guard); };
        const int index = workspace_->addTab(page, q(name)); workspace_->setCurrentIndex(index);
    }
    void refresh_page(DataPage* page) {
        if (running_ || !page) return;
        const auto name = page->meta().name, database = catalog_.current; const auto query = page->query; QPointer<DataPage> guard(page); page->mark_stale();
        run_task(QStringLiteral("加载表数据"), [this, name, database, query](TaskOutput& out) { require_context(database); out.page = session_->browse_table(name, query); },
            [guard](const TaskOutput& out, const QString& error) { if (!guard) return; if (!error.isEmpty()) guard->show_error(error); else if (out.page) guard->set_page(*out.page); });
    }
    void edit_record(DataPage* page, bool edit) {
        if (running_ || page->stale()) return;
        const auto selected = page->selected_rows(); if (edit && selected.size() != 1) return;
        const auto row = edit ? std::optional<minidb::Row>(selected.front()) : std::nullopt;
        const auto database = catalog_.current, name = page->meta().name;
        auto* dialog = new RecordDialog(name, page->page().columns, row, this); QPointer<RecordDialog> guard(dialog);
        dialog->on_save = [this, guard, row, database, name](std::vector<minidb::Value> values) {
            guard->set_busy(true);
            run_task(QStringLiteral("保存记录"), [this, database, name, row, values](TaskOutput& out) { require_context(database); out.results.push_back(row ? session_->update_row(name, *row, values) : session_->insert_row(name, values)); },
                [this, guard](const TaskOutput&, const QString& error) { finish_form(guard, error); }, true);
        }; dialog->open();
    }
    void delete_records(DataPage* page) {
        if (running_) return; const auto rows = page->selected_rows(); if (rows.empty()) return;
        const auto name = page->meta().name, database = catalog_.current;
        if (QMessageBox::question(this, QStringLiteral("删除记录"), QStringLiteral("确认从表 %1 删除选中的 %2 条记录？").arg(q(name)).arg(rows.size()), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        run_task(QStringLiteral("删除记录"), [this, name, database, rows](TaskOutput& out) { require_context(database); out.results.push_back(session_->delete_rows(name, rows)); }, {}, true);
    }
    void show_structure(const std::string& name) {
        const auto meta = table_meta(name); if (!meta) return;
        auto* dialog = new QDialog(this); dialog->setAttribute(Qt::WA_DeleteOnClose); dialog->setObjectName("structureDialog"); dialog->setWindowTitle(QStringLiteral("表结构 · ") + q(name)); dialog->resize(800, 420); auto* layout = new QVBoxLayout(dialog);
        auto* table = new QTableWidget(static_cast<int>(meta->columns.size()), 6, dialog); table->setHorizontalHeaderLabels({QStringLiteral("字段"), QStringLiteral("类型"), QStringLiteral("非空"), QStringLiteral("主键"), QStringLiteral("唯一"), QStringLiteral("外键引用")}); table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->horizontalHeader()->setStretchLastSection(true);
        for (int r = 0; r < table->rowCount(); ++r) { const auto& c = meta->columns[r]; const QStringList values = {q(c.name), type_name(c.type) + (c.type == minidb::DataType::VarChar ? QString("(%1)").arg(c.varchar_length) : ""), c.not_null ? QStringLiteral("是") : QStringLiteral("否"), c.primary_key ? QStringLiteral("是") : "", c.unique ? QStringLiteral("是") : "", c.references_table.empty() ? "" : q(c.references_table + "." + c.references_column)}; for (int i = 0; i < values.size(); ++i) table->setItem(r, i, new QTableWidgetItem(values[i])); }
        layout->addWidget(table); layout->addWidget(new QLabel(QStringLiteral("已有表的新增、删除或修改字段暂不支持。"), dialog)); auto* close = new QPushButton(QStringLiteral("关闭"), dialog); connect(close, &QPushButton::clicked, dialog, &QDialog::accept); layout->addWidget(close); dialog->open();
    }
    void manage_indexes(const std::string& name) {
        const auto meta = table_meta(name); if (!meta || running_) return;
        auto* dialog = new IndexDialog(*meta, this); QPointer<IndexDialog> guard(dialog); const auto database = catalog_.current;
        auto perform = [this, guard, database, name](const std::string& sql) {
            guard->set_busy(true);
            run_task(QStringLiteral("更新索引"), [this, sql, database](TaskOutput& out) { require_context(database); out.results.push_back(session_->execute(sql)); },
                [this, guard, name](const TaskOutput&, const QString& error) { finish_form(guard, error, false); if (guard) if (auto table = table_meta(name)) guard->set_indexes(table->indexes); }, true);
        };
        dialog->on_create = [perform, name](const std::string& index, const std::string& column, bool unique) { perform("CREATE " + std::string(unique ? "UNIQUE " : "") + "INDEX " + index + " ON " + name + "(" + column + ")"); };
        dialog->on_drop = [perform, name](const std::string& index) { perform("DROP INDEX " + index + " ON " + name); }; dialog->open();
    }
    void delete_object(const std::string& name, bool database) {
        if (running_) return;
        auto* dialog = new NameDialog(database ? QStringLiteral("删除数据库") : QStringLiteral("删除表"), QStringLiteral("此操作会删除对象及数据。请输入名称 %1 确认。" ).arg(q(name)), q(name), this); QPointer<NameDialog> guard(dialog);
        const auto current = catalog_.current;
        dialog->on_save = [this, guard, name, database, current](QString) {
            guard->set_busy(true);
            run_task(database ? QStringLiteral("删除数据库") : QStringLiteral("删除表"), [this, database, name, current](TaskOutput& out) {
                if (!database) { require_context(current); out.results.push_back(session_->execute("DROP TABLE " + name)); return; }
                if (session_->in_transaction()) throw minidb::DbError("DROP DATABASE is not allowed inside a transaction");
                const auto previous = session_->current_database(); const bool selected = previous == name;
                if (selected) session_->clear_database();
                try { engine_->drop_database(name); }
                catch (...) { if (selected) session_->execute("USE " + previous); throw; }
                if (selected) { const auto databases = engine_->list_databases(); if (!databases.empty()) session_->execute("USE " + databases.front()); }
            }, [this, guard](const TaskOutput&, const QString& error) { finish_form(guard, error); }, true);
        }; dialog->open();
    }
    void context_menu(QPoint point) {
        if (running_) return; auto* item = tree_->itemAt(point); if (!item) return;
        while (item && item->data(0, Qt::UserRole).toString().isEmpty()) item = item->parent(); if (!item) return;
        const auto kind = item->data(0, Qt::UserRole).toString(), name = item->data(0, Qt::UserRole + 1).toString(); QMenu menu(this);
        if (kind == "database") {
            menu.addAction(QStringLiteral("选择数据库"), this, [this, name] { use_database(utf8(name)); });
            menu.addAction(QStringLiteral("新建表"), this, [this, name] { use_database(utf8(name), [this] { create_table(); }); });
            menu.addSeparator(); menu.addAction(QStringLiteral("删除数据库…"), this, [this, name] { delete_object(utf8(name), true); });
        } else if (kind == "table") {
            menu.addAction(QStringLiteral("打开数据"), this, [this, name] { open_table(utf8(name)); });
            menu.addAction(QStringLiteral("查看结构"), this, [this, name] { show_structure(utf8(name)); });
            menu.addAction(QStringLiteral("索引管理"), this, [this, name] { manage_indexes(utf8(name)); });
            menu.addSeparator(); menu.addAction(QStringLiteral("删除表…"), this, [this, name] { delete_object(utf8(name), false); });
        }
        menu.exec(tree_->viewport()->mapToGlobal(point));
    }
    void transaction(const std::string& command) { if (catalog_.current.empty()) return; run_task(QStringLiteral("事务操作"), [this, command](TaskOutput& out) { out.results.push_back(session_->execute(command)); }, {}, true); }
    void execute_sql() {
        if (running_ || catalog_.root.isEmpty()) return;
        workspace_->setCurrentWidget(sql_workbench_);
        const auto text = editor_->textCursor().hasSelection() ? editor_->textCursor().selectedText().replace(QChar::ParagraphSeparator, '\n') : editor_->toPlainText();
        const auto statements = minidb::split_sql_statements(utf8(text)); if (statements.empty()) return;
        run_task(QStringLiteral("执行 SQL"), [this, statements](TaskOutput& out) { for (const auto& sql : statements) { if (cancel_) break; out.results.push_back(session_->execute(sql)); } },
            [this](const TaskOutput& out, const QString&) { for (const auto& result : out.results) add_result(result); }, true);
    }
    void add_result(minidb::QueryResult result) {
        auto shared = std::make_shared<minidb::QueryResult>(std::move(result)); auto* widget = new QWidget(sql_results_); auto* layout = new QVBoxLayout(widget);
        auto* bar = new QHBoxLayout; bar->addWidget(new QLabel(QStringLiteral("%1 行 · 影响 %2 行 · %3 ms").arg(shared->rows.size()).arg(shared->affected_rows).arg(shared->elapsed_ms, 0, 'f', 2), widget)); auto* save = new QPushButton(QStringLiteral("导出 CSV"), widget); bar->addWidget(save); connect(save, &QPushButton::clicked, widget, [shared, widget] { export_csv(*shared, widget); }); layout->addLayout(bar);
        if (!shared->message.empty()) layout->addWidget(new QLabel(q(shared->message), widget)); auto* table = new QTableView(widget); table->setModel(new ResultModel(shared, table)); table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->horizontalHeader()->setStretchLastSection(true); layout->addWidget(table);
        sql_results_->setCurrentIndex(sql_results_->addTab(widget, shared->columns.empty() ? QStringLiteral("操作结果") : QStringLiteral("查询结果")));
    }
    void log(const QString& message) { messages_->appendPlainText(message); }
};
} // namespace minidb_gui

using minidb_gui::MainWindow;
int main(int argc, char** argv) {
    QApplication app(argc, argv); QApplication::setStyle(QStyleFactory::create("Fusion"));
    minidb_gui::configure_application_font();
    QString data = QDir::current().absoluteFilePath("data"); const auto args = QCoreApplication::arguments();
    for (int i = 1; i + 1 < args.size(); ++i) if (args[i] == "--data") data = args[i + 1];
    MainWindow window(data); window.show();
    if (args.contains("--smoke-test")) QTimer::singleShot(500, &app, &QCoreApplication::quit);
    return QApplication::exec();
}
