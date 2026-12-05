#pragma once
#include "widgets.hpp"

namespace minidb_gui {
class NameDialog final : public FormDialog {
public:
    NameDialog(QString title, QString prompt, QString confirmation, QWidget* parent) : FormDialog(parent), confirmation_(std::move(confirmation)) {
        setObjectName("nameDialog"); setWindowTitle(title); resize(460, 220);
        auto* form = new QFormLayout(body_); name_ = new QLineEdit(body_); name_->setObjectName("objectNameInput");
        form->addRow(new QLabel(prompt, body_)); form->addRow(QStringLiteral("名称"), name_);
        if (!confirmation_.isEmpty()) buttons_->button(QDialogButtonBox::Save)->setText(QStringLiteral("确认删除"));
        connect(buttons_, &QDialogButtonBox::accepted, this, [this] {
            const auto value = name_->text().trimmed();
            if (!confirmation_.isEmpty() && value != confirmation_) { show_error(QStringLiteral("请输入完全一致的名称以确认删除。")); return; }
            if (confirmation_.isEmpty() && !identifier(value)) { show_error(QStringLiteral("名称只能使用英文字母、数字和下划线，且不能以数字开头。")); return; }
            if (on_save) on_save(value);
        });
    }
    std::function<void(QString)> on_save;
private:
    QLineEdit* name_; QString confirmation_;
};

class CreateTableDialog final : public FormDialog {
public:
    CreateTableDialog(std::vector<TableMeta> tables, QWidget* parent) : FormDialog(parent), tables_(std::move(tables)) {
        setObjectName("createTableDialog"); setWindowTitle(QStringLiteral("新建表")); resize(1040, 530);
        auto* layout = new QVBoxLayout(body_); auto* form = new QFormLayout;
        name_ = new QLineEdit(body_); name_->setObjectName("tableName"); form->addRow(QStringLiteral("表名"), name_); layout->addLayout(form);
        grid_ = new QTableWidget(0, 8, body_); grid_->setObjectName("fieldGrid");
        grid_->setHorizontalHeaderLabels({QStringLiteral("字段名"), QStringLiteral("类型"), QStringLiteral("长度（字节）"), QStringLiteral("主键"), QStringLiteral("非空"), QStringLiteral("唯一"), QStringLiteral("引用表"), QStringLiteral("引用字段")});
        grid_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive); grid_->horizontalHeader()->setMinimumSectionSize(54); grid_->horizontalHeader()->setStretchLastSection(true);
        const int widths[] = {145, 110, 120, 58, 58, 58, 145, 160};
        for (int c = 0; c < 8; ++c) grid_->setColumnWidth(c, widths[c]);
        grid_->setSelectionBehavior(QAbstractItemView::SelectRows); layout->addWidget(grid_);
        auto* bar = new QHBoxLayout;
        auto button = [&](QString label, QString id, std::function<void()> fn) { auto* b = new QPushButton(label, body_); b->setObjectName(id); connect(b, &QPushButton::clicked, this, fn); bar->addWidget(b); };
        button(QStringLiteral("添加字段"), "addField", [this] { minidb::Column c; c.name = "field_" + std::to_string(fields_.size() + 1); c.type = minidb::DataType::VarChar; add_field(c); });
        button(QStringLiteral("移除字段"), "removeField", [this] { auto cols = columns(); const int r = grid_->currentRow(); if (r >= 0) { cols.erase(cols.begin() + r); rebuild(cols); } });
        button(QStringLiteral("上移"), "fieldUp", [this] { move(-1); }); button(QStringLiteral("下移"), "fieldDown", [this] { move(1); }); bar->addStretch(); layout->addLayout(bar);
        layout->addWidget(new QLabel(QStringLiteral("VARCHAR 按 UTF-8 字节计长。仅支持一个单列主键；外键目标必须唯一且类型相同。"), body_));
        minidb::Column id; id.name = "id"; id.primary_key = id.not_null = id.unique = true; add_field(id);
        connect(buttons_, &QDialogButtonBox::accepted, this, [this] {
            const auto name = name_->text().trimmed();
            if (!identifier(name)) { show_error(QStringLiteral("表名无效，请使用英文字母、数字和下划线。")); return; }
            auto cols = columns(); QSet<QString> names; int primary = 0;
            if (cols.empty()) { show_error(QStringLiteral("请至少定义一个字段。")); return; }
            for (const auto& c : cols) {
                const auto n = q(c.name);
                if (!identifier(n) || names.contains(n.toLower())) { show_error(QStringLiteral("字段名无效或重复：") + n); return; }
                names.insert(n.toLower()); primary += c.primary_key;
                if (!c.references_table.empty() && c.references_column.empty()) { show_error(QStringLiteral("请选择有效的外键引用字段。")); return; }
            }
            if (primary > 1) { show_error(QStringLiteral("只允许一个单列主键。")); return; }
            show_error({}); if (on_save) on_save(utf8(name), std::move(cols));
        });
    }
    std::function<void(std::string, std::vector<minidb::Column>)> on_save;
private:
    struct Field { QLineEdit* name; QComboBox* type; QSpinBox* length; QCheckBox* primary; QCheckBox* required; QCheckBox* unique; QComboBox* ref_table; QComboBox* ref_column; };
    QLineEdit* name_; QTableWidget* grid_; std::vector<Field> fields_; std::vector<TableMeta> tables_;
    std::vector<minidb::Column> columns() const {
        std::vector<minidb::Column> result;
        for (const auto& f : fields_) {
            minidb::Column c; c.name = utf8(f.name->text().trimmed()); c.type = static_cast<minidb::DataType>(f.type->currentIndex() + 1);
            c.varchar_length = f.length->value(); c.primary_key = f.primary->isChecked(); c.not_null = c.primary_key || f.required->isChecked(); c.unique = c.primary_key || f.unique->isChecked();
            c.references_table = utf8(f.ref_table->currentData().toString()); c.references_column = utf8(f.ref_column->currentData().toString()); result.push_back(c);
        }
        return result;
    }
    void update_reference(std::size_t row) {
        auto& f = fields_.at(row); const auto previous = f.ref_column->currentData().toString();
        f.ref_column->clear(); f.ref_column->addItem(QStringLiteral("请选择"), "");
        for (const auto& t : tables_) if (q(t.name) == f.ref_table->currentData().toString()) {
            for (const auto& c : t.columns) {
                bool unique = c.unique || c.primary_key;
                for (const auto& index : t.indexes) unique = unique || (index.unique && q(index.column).compare(q(c.name), Qt::CaseInsensitive) == 0);
                if (unique && static_cast<int>(c.type) == f.type->currentIndex() + 1) f.ref_column->addItem(q(c.name), q(c.name));
            }
        }
        const int i = f.ref_column->findData(previous); f.ref_column->setCurrentIndex(i < 0 ? 0 : i);
        f.ref_column->setEnabled(!f.ref_table->currentData().toString().isEmpty());
        f.length->setEnabled(f.type->currentIndex() + 1 == static_cast<int>(minidb::DataType::VarChar));
    }
    void add_field(const minidb::Column& c) {
        const int r = grid_->rowCount(); grid_->insertRow(r);
        Field f; f.name = new QLineEdit(q(c.name)); f.type = new QComboBox; f.type->addItems({"BIGINT", "DOUBLE", "VARCHAR", "BOOLEAN"}); f.type->setCurrentIndex(static_cast<int>(c.type) - 1);
        f.length = new QSpinBox; f.length->setRange(1, 2147483647); f.length->setValue(static_cast<int>(c.varchar_length));
        f.primary = new QCheckBox; f.primary->setChecked(c.primary_key); f.required = new QCheckBox; f.required->setChecked(c.not_null); f.unique = new QCheckBox; f.unique->setChecked(c.unique);
        f.ref_table = new QComboBox; f.ref_table->addItem(QStringLiteral("无"), ""); for (const auto& t : tables_) f.ref_table->addItem(q(t.name), q(t.name));
        f.ref_table->setCurrentIndex(std::max(0, f.ref_table->findData(q(c.references_table)))); f.ref_column = new QComboBox;
        const QList<QWidget*> widgets = {f.name, f.type, f.length, f.primary, f.required, f.unique, f.ref_table, f.ref_column};
        for (int col = 0; col < widgets.size(); ++col) grid_->setCellWidget(r, col, widgets[col]);
        fields_.push_back(f); update_reference(r); f.ref_column->setCurrentIndex(std::max(0, f.ref_column->findData(q(c.references_column))));
        auto set_primary = [this, r](bool checked) {
            auto& field = fields_.at(r); if (checked) { field.required->setChecked(true); field.unique->setChecked(true); }
            field.required->setEnabled(!checked); field.unique->setEnabled(!checked);
        };
        set_primary(c.primary_key); connect(f.primary, &QCheckBox::toggled, this, set_primary);
        connect(f.type, &QComboBox::currentIndexChanged, this, [this, r] { update_reference(r); });
        connect(f.ref_table, &QComboBox::currentIndexChanged, this, [this, r] { update_reference(r); });
        grid_->selectRow(r);
    }
    void rebuild(const std::vector<minidb::Column>& cols) { fields_.clear(); grid_->setRowCount(0); for (const auto& c : cols) add_field(c); }
    void move(int delta) { const int r = grid_->currentRow(), target = r + delta; if (r < 0 || target < 0 || target >= grid_->rowCount()) return; auto cols = columns(); std::swap(cols[r], cols[target]); rebuild(cols); grid_->selectRow(target); }
};

class IndexDialog final : public FormDialog {
public:
    IndexDialog(TableMeta table, QWidget* parent) : FormDialog(parent), table_(std::move(table)) {
        setObjectName("indexDialog"); setWindowTitle(QStringLiteral("索引管理 · ") + q(table_.name));
        auto* layout = new QVBoxLayout(body_); grid_ = new QTableWidget(0, 4, body_); grid_->setObjectName("indexGrid");
        grid_->setHorizontalHeaderLabels({QStringLiteral("索引名"), QStringLiteral("字段"), QStringLiteral("唯一"), QStringLiteral("来源")}); grid_->setEditTriggers(QAbstractItemView::NoEditTriggers); grid_->setSelectionBehavior(QAbstractItemView::SelectRows); grid_->setSelectionMode(QAbstractItemView::SingleSelection); grid_->horizontalHeader()->setStretchLastSection(true); layout->addWidget(grid_);
        auto* form = new QFormLayout; name_ = new QLineEdit(body_); name_->setObjectName("indexName"); column_ = new QComboBox(body_); column_->setObjectName("indexColumn");
        for (const auto& c : table_.columns) column_->addItem(q(c.name)); unique_ = new QCheckBox(QStringLiteral("不允许重复的非 NULL 值"), body_); unique_->setObjectName("indexUnique");
        form->addRow(QStringLiteral("索引名"), name_); form->addRow(QStringLiteral("字段"), column_); form->addRow(QStringLiteral("唯一索引"), unique_); layout->addLayout(form);
        auto* drop = new QPushButton(QStringLiteral("删除选中索引"), body_); drop->setObjectName("dropIndex"); layout->addWidget(drop);
        buttons_->button(QDialogButtonBox::Save)->setText(QStringLiteral("创建索引")); buttons_->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("关闭"));
        connect(buttons_, &QDialogButtonBox::accepted, this, [this] {
            const auto name = name_->text().trimmed();
            if (!identifier(name)) { show_error(QStringLiteral("请输入有效索引名。")); return; }
            if (on_create) on_create(utf8(name), utf8(column_->currentText()), unique_->isChecked());
        });
        connect(drop, &QPushButton::clicked, this, [this] {
            const int r = grid_->currentRow(); if (r < 0) return;
            const auto index = table_.indexes.at(r);
            if (index.constraint_owned) { show_error(QStringLiteral("主键或唯一约束的自动索引不能直接删除。")); return; }
            if (QMessageBox::question(this, QStringLiteral("删除索引"), QStringLiteral("确认删除索引 %1？").arg(q(index.name)), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes && on_drop) on_drop(index.name);
        });
        set_indexes(table_.indexes);
    }
    void set_indexes(std::vector<minidb::IndexInfo> indexes) {
        table_.indexes = std::move(indexes); grid_->setRowCount(static_cast<int>(table_.indexes.size()));
        for (int r = 0; r < grid_->rowCount(); ++r) {
            const auto& i = table_.indexes[r]; const QStringList values = {q(i.name), q(i.column), i.unique ? QStringLiteral("是") : QStringLiteral("否"), i.constraint_owned ? QStringLiteral("约束自动创建") : QStringLiteral("用户创建")};
            for (int c = 0; c < values.size(); ++c) grid_->setItem(r, c, new QTableWidgetItem(values[c]));
        }
    }
    std::function<void(std::string, std::string, bool)> on_create;
    std::function<void(std::string)> on_drop;
private:
    TableMeta table_; QTableWidget* grid_; QLineEdit* name_; QComboBox* column_; QCheckBox* unique_;
};
} // namespace minidb_gui
