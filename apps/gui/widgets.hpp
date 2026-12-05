#pragma once
#include "minidb/minidb.hpp"
#include <QtWidgets>
#include <cmath>
#include <functional>
#include <memory>

namespace minidb_gui {
inline void configure_application_font() {
#ifdef Q_OS_WIN
    QString family = QStringLiteral("Microsoft YaHei UI");
    if (QApplication::platformName() == "offscreen") {
        const auto path = QDir(qEnvironmentVariable("WINDIR", "C:/Windows")).filePath("Fonts/msyh.ttc");
        const int font = QFontDatabase::addApplicationFont(path);
        const auto families = QFontDatabase::applicationFontFamilies(font);
        if (!families.isEmpty()) family = families.front();
    }
    QApplication::setFont(QFont(family, 10));
#endif
}
inline QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<int>(s.size())); }
inline std::string utf8(const QString& s) { return s.toUtf8().toStdString(); }
inline QString type_name(minidb::DataType type) {
    switch (type) {
        case minidb::DataType::Int: return "BIGINT";
        case minidb::DataType::Double: return "DOUBLE";
        case minidb::DataType::VarChar: return "VARCHAR";
        case minidb::DataType::Boolean: return "BOOLEAN";
    }
    return {};
}
inline bool identifier(const QString& s) {
    return QRegularExpression("^[A-Za-z_][A-Za-z0-9_]*$").match(s).hasMatch();
}
inline QString friendly_error(const QString& detail) {
    QString explanation = QStringLiteral("操作未完成，请检查输入后重试。");
    if (detail.contains("UNIQUE")) explanation = QStringLiteral("唯一值重复，请修改主键或唯一字段。");
    else if (detail.contains("FOREIGN KEY") || detail.contains("Referenced") || detail.contains("Table does not exist")) explanation = QStringLiteral("表或外键引用不符合要求，请检查引用关系。");
    else if (detail.contains("NOT NULL")) explanation = QStringLiteral("必填字段不能设为 NULL。");
    else if (detail.contains("Record changed") || detail.contains("Record schema")) explanation = QStringLiteral("记录或表结构已变化，请关闭表单、刷新数据后重试。");
    else if (detail.contains("already exists") || detail.contains("Duplicate column")) explanation = QStringLiteral("名称已存在，请使用其他名称。");
    else if (detail.contains("VARCHAR")) explanation = QStringLiteral("文本超出字段允许的 UTF-8 字节长度。");
    else if (detail.contains("transaction") || detail.contains("Transaction")) explanation = QStringLiteral("请检查事务状态，必要时先提交或回滚。");
    else if (detail.contains("already in use")) explanation = QStringLiteral("数据目录被其他 MiniDB 占用，请先关闭另一个程序。");
    return explanation + "\n" + QStringLiteral("详细信息：") + detail;
}
struct TableMeta {
    std::string name;
    std::vector<minidb::Column> columns;
    std::vector<minidb::IndexInfo> indexes;
};
struct Catalog {
    QString root;
    std::vector<std::string> databases;
    std::string current;
    bool transaction{false};
    std::vector<TableMeta> tables;
};

class FormDialog : public QDialog {
public:
    explicit FormDialog(QWidget* parent) : QDialog(parent) {
        setAttribute(Qt::WA_DeleteOnClose); setModal(true); resize(640, 440);
        layout_ = new QVBoxLayout(this);
        body_ = new QWidget(this); layout_->addWidget(body_);
        error_ = new QLabel(this); error_->setWordWrap(true); error_->setTextFormat(Qt::PlainText); error_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        error_->setStyleSheet(palette().color(QPalette::Window).lightness() < 128 ? "color: #ff9b9b;" : "color: #ac2222;"); error_->setObjectName("formError"); layout_->addWidget(error_);
        buttons_ = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        buttons_->button(QDialogButtonBox::Save)->setText(QStringLiteral("保存"));
        buttons_->button(QDialogButtonBox::Save)->setObjectName("saveForm");
        buttons_->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        connect(buttons_, &QDialogButtonBox::rejected, this, &QDialog::reject); layout_->addWidget(buttons_);
    }
    void set_busy(bool busy) { busy_ = busy; body_->setEnabled(!busy); buttons_->setEnabled(!busy); }
    void show_error(const QString& message) { error_->setText(message); }
    void reject() override { if (!busy_) QDialog::reject(); }
protected:
    QWidget* body_;
    QVBoxLayout* layout_;
    QLabel* error_;
    QDialogButtonBox* buttons_;
    bool busy_{false};
    void closeEvent(QCloseEvent* event) override { if (busy_) event->ignore(); else QDialog::closeEvent(event); }
};

class ValueInput final : public QWidget {
public:
    ValueInput(minidb::Column column, const std::optional<minidb::Value>& initial, QWidget* parent, bool filter = false)
        : QWidget(parent), column_(std::move(column)) {
        auto* layout = new QHBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0);
        if (column_.type == minidb::DataType::Boolean) {
            boolean_ = new QComboBox(this); boolean_->addItems({"TRUE", "FALSE"}); layout->addWidget(boolean_);
        } else if (column_.type == minidb::DataType::VarChar) {
            text_ = new QPlainTextEdit(this); text_->setMaximumHeight(66); text_->setTabChangesFocus(true); layout->addWidget(text_);
        } else { number_ = new QLineEdit(this); layout->addWidget(number_); }
        null_ = new QCheckBox("NULL", this); null_->setObjectName("nullValue");
        null_->setEnabled(!filter && !column_.not_null && !column_.primary_key); null_->setVisible(!filter); layout->addWidget(null_);
        if (initial && !initial->is_null) {
            if (text_) text_->setPlainText(q(initial->text));
            if (boolean_) boolean_->setCurrentIndex(initial->boolean ? 0 : 1);
            if (number_) number_->setText(initial->type == minidb::DataType::Double ? QString::number(initial->floating, 'g', 17) : QString::number(initial->integer));
        }
        connect(null_, &QCheckBox::toggled, this, [this](bool checked) {
            if (text_) text_->setEnabled(!checked); if (number_) number_->setEnabled(!checked); if (boolean_) boolean_->setEnabled(!checked);
        });
        null_->setChecked(null_->isEnabled() && (!initial || initial->is_null));
    }
    minidb::Value value() const {
        if (null_->isChecked()) return minidb::Value::null(column_.type);
        if (text_) {
            const auto value = utf8(text_->toPlainText());
            if (value.size() > column_.varchar_length) throw std::runtime_error(utf8(QStringLiteral("字段 %1 超出 %2 字节限制。").arg(q(column_.name)).arg(column_.varchar_length)));
            return minidb::Value::string_value(value);
        }
        if (boolean_) return minidb::Value::boolean_value(boolean_->currentIndex() == 0);
        bool ok = false;
        if (column_.type == minidb::DataType::Int) {
            const auto value = number_->text().trimmed().toLongLong(&ok);
            if (ok) return minidb::Value::integer_value(value);
        } else {
            const auto value = number_->text().trimmed().toDouble(&ok);
            if (ok && std::isfinite(value)) return minidb::Value::double_value(value);
        }
        throw std::runtime_error(utf8(QStringLiteral("字段 %1 需要有效的 %2 数值。").arg(q(column_.name), type_name(column_.type))));
    }
private:
    minidb::Column column_;
    QLineEdit* number_{nullptr}; QPlainTextEdit* text_{nullptr}; QComboBox* boolean_{nullptr}; QCheckBox* null_;
};

class RecordDialog final : public FormDialog {
public:
    RecordDialog(const std::string& table, const std::vector<minidb::Column>& columns, const std::optional<minidb::Row>& row, QWidget* parent)
        : FormDialog(parent) {
        setObjectName("recordDialog"); setWindowTitle((row ? QStringLiteral("编辑记录 · ") : QStringLiteral("新增记录 · ")) + q(table));
        auto* layout = new QVBoxLayout(body_); auto* scroll = new QScrollArea(body_); scroll->setWidgetResizable(true);
        auto* fields = new QWidget(scroll); auto* form = new QFormLayout(fields);
        for (std::size_t c = 0; c < columns.size(); ++c) {
            auto* input = new ValueInput(columns[c], row ? std::optional<minidb::Value>(row->values[c]) : std::nullopt, fields);
            input->setObjectName("value_" + q(columns[c].name)); inputs_.push_back(input);
            const auto required = columns[c].not_null || columns[c].primary_key;
            form->addRow(q(columns[c].name) + " · " + type_name(columns[c].type) + (required ? QStringLiteral("（必填）") : ""), input);
        }
        scroll->setWidget(fields); layout->addWidget(scroll);
        connect(buttons_, &QDialogButtonBox::accepted, this, [this] {
            try { std::vector<minidb::Value> values; for (auto* input : inputs_) values.push_back(input->value()); show_error({}); if (on_save) on_save(values); }
            catch (const std::exception& e) { show_error(q(e.what())); }
        });
    }
    std::function<void(std::vector<minidb::Value>)> on_save;
private:
    std::vector<ValueInput*> inputs_;
};

class ResultModel final : public QAbstractTableModel {
public:
    ResultModel(std::shared_ptr<const minidb::QueryResult> result, QObject* parent) : QAbstractTableModel(parent), result_(std::move(result)) {}
    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : static_cast<int>(result_->rows.size()); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : static_cast<int>(result_->columns.size()); }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid()) return {};
        const auto& v = result_->rows.at(index.row()).at(index.column());
        if (role == Qt::DisplayRole) return q(v.to_string());
        if (role == Qt::ForegroundRole && v.is_null) return QColor(Qt::gray);
        return {};
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole) return {};
        return orientation == Qt::Horizontal ? QVariant(q(result_->columns.at(section))) : QVariant(section + 1);
    }
    std::shared_ptr<const minidb::QueryResult> result() const { return result_; }
private:
    std::shared_ptr<const minidb::QueryResult> result_;
};
inline void export_csv(const minidb::QueryResult& result, QWidget* parent) {
    const auto path = QFileDialog::getSaveFileName(parent, QStringLiteral("导出 CSV"), QDir::homePath() + "/result.csv", "CSV (*.csv)");
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) { QMessageBox::warning(parent, QStringLiteral("导出失败"), file.errorString()); return; }
    QTextStream out(&file);
    auto cell = [](QString value) { value.replace('"', "\"\""); return '"' + value + '"'; };
    for (std::size_t c = 0; c < result.columns.size(); ++c) { if (c) out << ','; out << cell(q(result.columns[c])); } out << '\n';
    for (const auto& row : result.rows) { for (std::size_t c = 0; c < row.size(); ++c) { if (c) out << ','; out << cell(q(row[c].to_string())); } out << '\n'; }
    out.flush();
    if (out.status() != QTextStream::Ok || file.error() != QFileDevice::NoError) QMessageBox::warning(parent, QStringLiteral("导出失败"), QStringLiteral("写入不完整，请检查磁盘空间和目录权限。"));
}
} // namespace minidb_gui
