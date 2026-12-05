#define main minidb_application_entry
#include "../../apps/gui/main.cpp"
#undef main
#include <chrono>
#include <iostream>

using namespace minidb_gui;
static std::filesystem::path screenshots;
static void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class F> static void wait_for(F done) {
    QElapsedTimer timer; timer.start();
    while (!done()) { if (timer.elapsed() > 20000) throw std::runtime_error("GUI operation timed out"); QApplication::processEvents(); QThread::msleep(3); }
    QApplication::processEvents(); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}
static void idle(MainWindow& w) { wait_for([&] { return !w.property("busy").toBool(); }); }
template<class T> static T* widget(QObject& root, const char* name) { auto* p = root.findChild<T*>(QString::fromUtf8(name)); require(p, name); return p; }
static void click(QObject& root, const char* name) { auto* b = widget<QPushButton>(root, name); require(b->isEnabled(), name); b->click(); }
static void action(MainWindow& w, const char* name) { auto* a = widget<QAction>(w, name); require(a->isEnabled(), name); a->trigger(); }
static QDialog* dialog(MainWindow& w, const char* name) { return widget<QDialog>(w, name); }
static void save(MainWindow& w, QDialog& d) { click(d, "saveForm"); idle(w); }
static DataPage* data_page(MainWindow& w) {
    auto* page = dynamic_cast<DataPage*>(widget<QTabWidget>(w, "workspace")->currentWidget()); require(page, "active data page"); return page;
}
static void value(QDialog& d, const std::string& column, const QString& input, bool null = false) {
    auto* field = d.findChild<QWidget*>("value_" + q(column)); require(field, "record field");
    auto* checkbox = widget<QCheckBox>(*field, "nullValue"); checkbox->setChecked(null);
    if (null) return;
    if (auto* text = field->findChild<QPlainTextEdit*>()) text->setPlainText(input);
    else if (auto* number = field->findChild<QLineEdit*>()) number->setText(input);
    else if (auto* boolean = field->findChild<QComboBox*>()) boolean->setCurrentText(input);
}
static void context(MainWindow& w, const QString& name, const QString& kind, const QString& label) {
    auto* tree = widget<QTreeWidget>(w, "objectTree"); QTreeWidgetItem* target = nullptr;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) if ((*it)->data(0, Qt::UserRole).toString() == kind && (*it)->data(0, Qt::UserRole + 1).toString() == name) { target = *it; break; }
    require(target, "context target"); tree->scrollToItem(target); bool triggered = false;
    QTimer::singleShot(0, [&] {
        auto* menu = dynamic_cast<QMenu*>(QApplication::activePopupWidget()); if (!menu) return;
        for (auto* a : menu->actions()) if (a->text() == label) { a->trigger(); triggered = true; break; }
        menu->close();
    });
    tree->customContextMenuRequested(tree->visualItemRect(target).center()); require(triggered, "context action"); idle(w);
}
static void yes() { QTimer::singleShot(0, [] { if (auto* box = dynamic_cast<QMessageBox*>(QApplication::activeModalWidget())) if (auto* button = box->button(QMessageBox::Yes)) button->click(); }); }
static void field(QTableWidget& grid, int r, const QString& name, int type) {
    dynamic_cast<QLineEdit*>(grid.cellWidget(r, 0))->setText(name); dynamic_cast<QComboBox*>(grid.cellWidget(r, 1))->setCurrentIndex(type - 1);
}
static void create_table(MainWindow& w, const QString& name, bool student) {
    action(w, "newTable"); auto* d = dialog(w, "createTableDialog"); widget<QLineEdit>(*d, "tableName")->setText(name); auto* grid = widget<QTableWidget>(*d, "fieldGrid");
    click(*d, "addField"); field(*grid, 1, student ? "name" : "title", 3); dynamic_cast<QSpinBox*>(grid->cellWidget(1, 2))->setValue(80); dynamic_cast<QCheckBox*>(grid->cellWidget(1, 4))->setChecked(true);
    if (student) {
        click(*d, "addField"); field(*grid, 2, "score", 2);
        click(*d, "addField"); field(*grid, 3, "active", 4);
        click(*d, "addField"); field(*grid, 4, "department_id", 1);
        auto* parent = dynamic_cast<QComboBox*>(grid->cellWidget(4, 6)); parent->setCurrentText("departments"); auto* col = dynamic_cast<QComboBox*>(grid->cellWidget(4, 7)); col->setCurrentText("id");
        require(col->currentText() == "id", "foreign key target");
        grid->selectRow(4); click(*d, "fieldUp"); click(*d, "fieldDown");
        click(*d, "addField"); click(*d, "removeField");
        require(grid->rowCount() == 5 && dynamic_cast<QComboBox*>(grid->cellWidget(4, 7))->currentText() == "id", "field reorder and remove preserve FK");
        require(d->grab().save(q((screenshots / "gui-create-table.png").u8string())), "create table screenshot");
    }
    save(w, *d); require(!w.findChild<QDialog*>("createTableDialog"), "create table succeeds"); require(data_page(w)->meta().name == utf8(name), "created table opens");
}
static void insert_student(MainWindow& w, int id, const QString& name, const QString& score, bool nullable = false) {
    click(*data_page(w), "addRecord"); auto* d = dialog(w, "recordDialog"); value(*d, "id", QString::number(id)); value(*d, "name", name);
    value(*d, "score", score, nullable); value(*d, "active", id == 2 ? "FALSE" : "TRUE", nullable); value(*d, "department_id", "1", nullable); save(w, *d);
    require(!w.findChild<QDialog*>("recordDialog"), "insert record succeeds");
}

int main(int argc, char** argv) {
    QApplication app(argc, argv); app.setQuitOnLastWindowClosed(false); configure_application_font();
    try {
        require(argc == 2, "Expected data root");
        screenshots = std::filesystem::u8path(argv[1]).parent_path().parent_path() / "results"; std::filesystem::create_directories(screenshots);
        const auto root = std::filesystem::u8path(argv[1]) / std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
        {
            MainWindow w(QString::fromUtf8(root.u8string().c_str())); w.show(); idle(w);
            require(widget<QTabWidget>(w, "workspace")->currentIndex() == 0, "graphical home by default");
            action(w, "newDatabase"); auto* nd = dialog(w, "nameDialog"); widget<QLineEdit>(*nd, "objectNameInput")->setText("school"); save(w, *nd);
            require(widget<QComboBox>(w, "databaseSelector")->currentText() == "school", "new database selected");
            create_table(w, "departments", false);
            click(*data_page(w), "addRecord"); auto* record = dialog(w, "recordDialog"); value(*record, "id", "1"); value(*record, "title", QStringLiteral("研发")); save(w, *record);
            create_table(w, "students", true);
            insert_student(w, 1, QStringLiteral("张三's\n备注"), "85.5"); insert_student(w, 2, QStringLiteral("李四"), "92"); insert_student(w, 3, "", "", true);
            auto* page = data_page(w); require(page->page().total_rows == 3 && page->page().rows[2].values[1].text.empty() && page->page().rows[2].values[2].is_null, "empty string and NULL distinct");
            require(w.grab().save(q((screenshots / "gui-records.png").u8string())), "clean data screenshot");
            click(*page, "addRecord"); record = dialog(w, "recordDialog"); value(*record, "id", "1"); value(*record, "name", QStringLiteral("保留输入")); save(w, *record);
            require(w.findChild<QDialog*>("recordDialog") == record && !widget<QLabel>(*record, "formError")->text().isEmpty(), "constraint error retains form");
            require(record->findChild<QWidget*>("value_name")->findChild<QPlainTextEdit*>()->toPlainText() == QStringLiteral("保留输入"), "input retained");
            record->reject(); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); require(page->page().total_rows == 3, "cancel does not write");
            auto* table = widget<QTableView>(*page, "dataTable"); table->selectRow(0); click(*page, "editRecord"); record = dialog(w, "recordDialog"); value(*record, "score", "invalid"); click(*record, "saveForm"); require(!w.property("busy").toBool() && !widget<QLabel>(*record, "formError")->text().isEmpty(), "numeric validation before task"); value(*record, "score", "90.5"); save(w, *record);
            require(page->page().rows[0].values[2].floating == 90.5, "selected record updated");
            click(*page, "filterData"); auto* fd = dialog(w, "filterDialog"); auto* fg = widget<QTableWidget>(*fd, "filterGrid");
            dynamic_cast<QComboBox*>(fg->cellWidget(0, 0))->setCurrentText("score"); dynamic_cast<QComboBox*>(fg->cellWidget(0, 1))->setCurrentIndex(5); fg->cellWidget(0, 2)->findChild<QLineEdit*>()->setText("90");
            click(*fd, "addFilter"); dynamic_cast<QComboBox*>(fg->cellWidget(1, 0))->setCurrentText("active"); fg->cellWidget(1, 2)->findChild<QComboBox*>()->setCurrentText("TRUE"); save(w, *fd);
            require(page->page().total_rows == 1 && page->page().rows[0].values[0].integer == 1, "AND numeric and boolean filtering");
            click(*page, "clearFilters"); idle(w); widget<QComboBox>(*page, "sortColumn")->setCurrentText("score"); idle(w); widget<QComboBox>(*page, "sortDirection")->setCurrentIndex(1); idle(w);
            require(page->page().rows[0].values[0].integer == 2 && page->page().rows.back().values[2].is_null, "sorting and NULL order");
            widget<QComboBox>(*page, "sortColumn")->setCurrentIndex(0); idle(w);
            context(w, "students", "table", QStringLiteral("查看结构")); auto* structure = dialog(w, "structureDialog"); require(structure->findChild<QTableWidget*>()->rowCount() == 5, "structure has fields"); structure->accept(); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            action(w, "beginTransaction"); idle(w); insert_student(w, 4, "rollback", "10"); action(w, "rollbackTransaction"); idle(w); require(page->page().total_rows == 3, "graphical writes join rollback");
            action(w, "beginTransaction"); idle(w); insert_student(w, 4, "commit", "10"); action(w, "commitTransaction"); idle(w); require(page->page().total_rows == 4, "graphical commit");
            // SQL is used only for the advanced-workbench compatibility and paging fixture.
            action(w, "showSql"); auto* editor = widget<QPlainTextEdit>(w, "sqlEditor"); QString sql = "INSERT INTO students VALUES ";
            for (int i = 100; i < 155; ++i) { if (i != 100) sql += ','; sql += QString("(%1, 'bulk', %1, TRUE, NULL)").arg(i); }
            editor->setPlainText(sql + ';'); click(w, "executeSql"); require(!widget<QAction>(w, "newTable")->isEnabled(), "conflicting action disabled"); idle(w);
            widget<QTabWidget>(w, "workspace")->setCurrentWidget(page); idle(w); require(page->page().total_rows == 59 && page->page().rows.size() == 50, "pagination first page");
            click(*page, "nextPage"); idle(w); require(page->page().offset == 50 && page->page().rows.size() == 9, "pagination next page");
            table = widget<QTableView>(*page, "dataTable"); table->selectAll(); yes(); click(*page, "deleteRecords"); idle(w);
            if (page->page().total_rows != 50 || page->page().offset != 0) std::cerr << "After deletion: total=" << page->page().total_rows << " offset=" << page->page().offset << "\n" << widget<QPlainTextEdit>(w, "operationMessages")->toPlainText().right(1600).toStdString() << '\n';
            require(page->page().total_rows == 50 && page->page().offset == 0, "deleting last page clamps offset");
            context(w, "students", "table", QStringLiteral("索引管理")); auto* index = dialog(w, "indexDialog"); auto* ig = widget<QTableWidget>(*index, "indexGrid");
            ig->selectRow(0); click(*index, "dropIndex"); require(widget<QLabel>(*index, "formError")->text().contains(QStringLiteral("不能")), "constraint index protected");
            widget<QLineEdit>(*index, "indexName")->setText("idx_name"); widget<QComboBox>(*index, "indexColumn")->setCurrentText("name"); widget<QCheckBox>(*index, "indexUnique")->setChecked(true); save(w, *index);
            require(!widget<QLabel>(*index, "formError")->text().isEmpty(), "duplicate unique index fails");
            widget<QCheckBox>(*index, "indexUnique")->setChecked(false); save(w, *index); require(ig->rowCount() == 2, "index created");
            for (int r = 0; r < ig->rowCount(); ++r) if (ig->item(r, 0)->text() == "idx_name") ig->selectRow(r);
            yes(); click(*index, "dropIndex"); idle(w); require(ig->rowCount() == 1, "user index removed"); index->reject(); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            context(w, "departments", "table", QStringLiteral("删除表…")); auto* drop = dialog(w, "nameDialog"); widget<QLineEdit>(*drop, "objectNameInput")->setText("wrong"); click(*drop, "saveForm"); require(!w.property("busy").toBool(), "typed deletion confirmation"); widget<QLineEdit>(*drop, "objectNameInput")->setText("departments"); save(w, *drop); require(!widget<QLabel>(*drop, "formError")->text().isEmpty(), "FK blocks parent drop"); drop->reject(); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            const auto screenshot = std::filesystem::u8path(argv[1]).parent_path().parent_path() / "results/gui-data-page.png"; std::filesystem::create_directories(screenshot.parent_path()); require(w.grab().save(q(screenshot.u8string())), "GUI screenshot");
            auto* workspace = widget<QTabWidget>(w, "workspace"); QPointer<QWidget> removed(page); workspace->tabCloseRequested(workspace->indexOf(page)); idle(w); require(removed.isNull(), "data page released");
            action(w, "showSql"); editor->setPlainText("SELECT COUNT(*) FROM students AS a JOIN students AS b ON a.id = b.id;"); click(w, "executeSql"); w.close(); require(w.isVisible(), "close waits for active task"); wait_for([&] { return !w.isVisible(); });
        }
        {
            MainWindow reopened(q(root.u8string())); reopened.show(); idle(reopened); context(reopened, "students", "table", QStringLiteral("打开数据"));
            require(data_page(reopened)->page().total_rows == 50, "reopened persisted graphical changes");
            action(reopened, "newDatabase"); auto* nd = dialog(reopened, "nameDialog"); widget<QLineEdit>(*nd, "objectNameInput")->setText("temporary"); save(reopened, *nd);
            require(widget<QTabWidget>(reopened, "workspace")->count() == 2, "switching database closes data pages");
            context(reopened, "temporary", "database", QStringLiteral("删除数据库…")); nd = dialog(reopened, "nameDialog"); widget<QLineEdit>(*nd, "objectNameInput")->setText("temporary"); save(reopened, *nd);
            require(widget<QComboBox>(reopened, "databaseSelector")->currentText() == "school", "delete selected database safely reselects");
            reopened.close();
        }
        std::cout << "[PASS] Chinese graphical CRUD, schemas, foreign keys, index management, filters, NULL, sorting, paging, transactions, persistence, SQL compatibility, safe close\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "[FAIL] GUI: " << e.what() << '\n'; return 1; }
}
