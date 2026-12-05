#pragma once
#include "widgets.hpp"

namespace minidb_gui {
class FilterDialog final : public FormDialog {
public:
    FilterDialog(std::vector<minidb::Column> columns, const std::vector<minidb::TableFilter>& filters, QWidget* parent)
        : FormDialog(parent), columns_(std::move(columns)) {
        setObjectName("filterDialog"); setWindowTitle(QStringLiteral("筛选数据 · 所有条件同时满足")); resize(740, 400);
        auto* layout = new QVBoxLayout(body_); grid_ = new QTableWidget(0, 3, body_); grid_->setObjectName("filterGrid");
        grid_->setHorizontalHeaderLabels({QStringLiteral("字段"), QStringLiteral("条件"), QStringLiteral("值")}); grid_->horizontalHeader()->setStretchLastSection(true); layout->addWidget(grid_);
        auto* bar = new QHBoxLayout; auto* add = new QPushButton(QStringLiteral("添加条件"), body_); add->setObjectName("addFilter"); auto* remove = new QPushButton(QStringLiteral("移除条件"), body_); bar->addWidget(add); bar->addWidget(remove); bar->addStretch(); layout->addLayout(bar);
        connect(add, &QPushButton::clicked, this, [this] { add_filter({}); });
        connect(remove, &QPushButton::clicked, this, [this] { const int r = grid_->currentRow(); if (r < 0) return; grid_->removeRow(r); rows_.erase(rows_.begin() + r); });
        for (const auto& filter : filters) add_filter(filter);
        if (filters.empty()) add_filter({});
        buttons_->button(QDialogButtonBox::Save)->setText(QStringLiteral("应用筛选"));
        connect(buttons_, &QDialogButtonBox::accepted, this, [this] {
            try {
                std::vector<minidb::TableFilter> filters;
                for (const auto& row : rows_) {
                    minidb::TableFilter f; f.column = columns_.at(row.column->currentIndex()).name; f.op = static_cast<minidb::FilterOp>(row.op->currentIndex());
                    if (f.op != minidb::FilterOp::IsNull && f.op != minidb::FilterOp::IsNotNull) f.value = row.value->value();
                    filters.push_back(f);
                }
                if (on_apply) on_apply(std::move(filters)); accept();
            } catch (const std::exception& e) { show_error(q(e.what())); }
        });
    }
    std::function<void(std::vector<minidb::TableFilter>)> on_apply;
private:
    struct FilterRow { QComboBox* column; QComboBox* op; ValueInput* value; };
    std::vector<minidb::Column> columns_; QTableWidget* grid_; std::vector<FilterRow> rows_;
    void add_filter(const minidb::TableFilter& filter) {
        if (columns_.empty()) return;
        const int r = grid_->rowCount(); grid_->insertRow(r);
        auto* column = new QComboBox; for (const auto& c : columns_) column->addItem(q(c.name)); column->setCurrentIndex(std::max(0, column->findText(q(filter.column))));
        auto* op = new QComboBox; op->addItems({QStringLiteral("等于 ="), QStringLiteral("不等于 ≠"), QStringLiteral("小于 <"), QStringLiteral("小于等于 ≤"), QStringLiteral("大于 >"), QStringLiteral("大于等于 ≥"), QStringLiteral("为空 NULL"), QStringLiteral("不为空")}); op->setCurrentIndex(static_cast<int>(filter.op));
        auto* input = new ValueInput(columns_[column->currentIndex()], filter.value.is_null ? std::nullopt : std::optional<minidb::Value>(filter.value), grid_, true);
        grid_->setCellWidget(r, 0, column); grid_->setCellWidget(r, 1, op); grid_->setCellWidget(r, 2, input); grid_->setRowHeight(r, 76); rows_.push_back({column, op, input});
        connect(column, &QComboBox::currentIndexChanged, this, [this, column] {
            for (std::size_t i = 0; i < rows_.size(); ++i) if (rows_[i].column == column) {
                rows_[i].value = new ValueInput(columns_[column->currentIndex()], std::nullopt, grid_, true);
                grid_->setCellWidget(static_cast<int>(i), 2, rows_[i].value); rows_[i].value->setEnabled(rows_[i].op->currentIndex() < 6); break;
            }
        });
        connect(op, &QComboBox::currentIndexChanged, this, [this, op] { for (auto& row : rows_) if (row.op == op) row.value->setEnabled(op->currentIndex() < 6); });
        input->setEnabled(op->currentIndex() < 6); grid_->selectRow(r);
    }
};

class DataPage final : public QWidget {
public:
    explicit DataPage(TableMeta meta, QWidget* parent) : QWidget(parent), meta_(std::move(meta)) {
        setObjectName("dataPage"); setProperty("tableName", q(meta_.name));
        auto* layout = new QVBoxLayout(this); auto* bar = new QHBoxLayout;
        auto button = [&](QString text, QString id, std::function<void()> fn) { auto* b = new QPushButton(text, this); b->setObjectName(id); connect(b, &QPushButton::clicked, this, fn); bar->addWidget(b); return b; };
        button(QStringLiteral("刷新"), "refreshData", [this] { if (on_refresh) on_refresh(); });
        add_ = button(QStringLiteral("新增记录"), "addRecord", [this] { if (on_add) on_add(); });
        edit_ = button(QStringLiteral("编辑记录"), "editRecord", [this] { if (on_edit) on_edit(); });
        remove_ = button(QStringLiteral("删除记录"), "deleteRecords", [this] { if (on_delete) on_delete(); });
        button(QStringLiteral("筛选…"), "filterData", [this] {
            auto* dialog = new FilterDialog(meta_.columns, query.filters, this);
            dialog->on_apply = [this](auto filters) { query.filters = std::move(filters); query.offset = 0; if (on_refresh) on_refresh(); }; dialog->open();
        });
        button(QStringLiteral("清除筛选"), "clearFilters", [this] { query.filters.clear(); query.offset = 0; if (on_refresh) on_refresh(); });
        button(QStringLiteral("导出本页 CSV"), "exportData", [this] { if (result_) export_csv(*result_, this); }); bar->addStretch(); layout->addLayout(bar);
        auto* sortbar = new QHBoxLayout; sortbar->addWidget(new QLabel(QStringLiteral("排序字段"), this));
        sort_ = new QComboBox(this); sort_->setObjectName("sortColumn"); sort_->addItem(QStringLiteral("默认顺序"), ""); for (const auto& c : meta_.columns) sort_->addItem(q(c.name), q(c.name)); sortbar->addWidget(sort_);
        direction_ = new QComboBox(this); direction_->addItems({QStringLiteral("升序"), QStringLiteral("降序")}); direction_->setObjectName("sortDirection"); sortbar->addWidget(direction_); sortbar->addStretch();
        filter_summary_ = new QLabel(this); sortbar->addWidget(filter_summary_); layout->addLayout(sortbar);
        auto sort_changed = [this] { query.order_column = utf8(sort_->currentData().toString()); query.descending = direction_->currentIndex() == 1; query.offset = 0; if (on_refresh) on_refresh(); };
        connect(sort_, &QComboBox::currentIndexChanged, this, sort_changed); connect(direction_, &QComboBox::currentIndexChanged, this, sort_changed);
        table_ = new QTableView(this); table_->setObjectName("dataTable"); table_->setEditTriggers(QAbstractItemView::NoEditTriggers); table_->setSelectionBehavior(QAbstractItemView::SelectRows); table_->setSelectionMode(QAbstractItemView::ExtendedSelection); table_->setAlternatingRowColors(true); table_->horizontalHeader()->setStretchLastSection(true); layout->addWidget(table_, 1);
        connect(table_, &QTableView::doubleClicked, this, [this] { if (!stale_ && on_edit) on_edit(); });
        auto* footer = new QHBoxLayout; prev_ = new QPushButton(QStringLiteral("上一页"), this); prev_->setObjectName("previousPage"); next_ = new QPushButton(QStringLiteral("下一页"), this); next_->setObjectName("nextPage");
        summary_ = new QLabel(QStringLiteral("正在加载…"), this); summary_->setObjectName("pageSummary"); size_ = new QComboBox(this); size_->addItems({"50", "100", "200"}); size_->setObjectName("pageSize"); footer->addWidget(prev_); footer->addWidget(next_); footer->addWidget(summary_); footer->addStretch(); footer->addWidget(new QLabel(QStringLiteral("每页行数"), this)); footer->addWidget(size_); layout->addLayout(footer);
        connect(prev_, &QPushButton::clicked, this, [this] { query.offset = query.offset > query.limit ? query.offset - query.limit : 0; if (on_refresh) on_refresh(); });
        connect(next_, &QPushButton::clicked, this, [this] { query.offset += query.limit; if (on_refresh) on_refresh(); });
        connect(size_, &QComboBox::currentIndexChanged, this, [this] { query.limit = size_->currentText().toUInt(); query.offset = 0; if (on_refresh) on_refresh(); });
        mark_stale();
    }
    minidb::TableQuery query;
    const TableMeta& meta() const { return meta_; }
    const minidb::TablePage& page() const { return page_; }
    bool stale() const { return stale_; }
    void mark_stale() { stale_ = true; add_->setEnabled(false); edit_->setEnabled(false); remove_->setEnabled(false); summary_->setText(QStringLiteral("数据待刷新")); }
    void show_error(const QString& error) { mark_stale(); summary_->setText(error); }
    void set_page(minidb::TablePage page) {
        page_ = std::move(page); meta_.columns = page_.columns; query.offset = page_.offset; stale_ = false;
        auto result = std::make_shared<minidb::QueryResult>(); for (const auto& c : page_.columns) result->columns.push_back(c.name); for (const auto& row : page_.rows) result->rows.push_back(row.values);
        result_ = result; auto* old = table_->model(); table_->setModel(new ResultModel(result, table_)); if (old) old->deleteLater();
        connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { selection_changed(); });
        prev_->setEnabled(query.offset > 0); next_->setEnabled(query.offset + page_.rows.size() < page_.total_rows);
        summary_->setText(QStringLiteral("共 %1 行 · 第 %2 页 · 本页 %3 行").arg(page_.total_rows).arg(query.offset / query.limit + 1).arg(page_.rows.size()));
        filter_summary_->setText(query.filters.empty() ? QStringLiteral("未筛选") : QStringLiteral("%1 个条件（同时满足）").arg(query.filters.size()));
        add_->setEnabled(true); selection_changed();
    }
    std::vector<minidb::Row> selected_rows() const {
        std::vector<minidb::Row> rows; if (stale_ || !table_->selectionModel()) return rows;
        for (const auto& index : table_->selectionModel()->selectedRows()) rows.push_back(page_.rows.at(index.row())); return rows;
    }
    std::function<void()> on_refresh, on_add, on_edit, on_delete;
private:
    TableMeta meta_; minidb::TablePage page_; std::shared_ptr<const minidb::QueryResult> result_; bool stale_{true};
    QTableView* table_; QPushButton *add_, *edit_, *remove_, *prev_, *next_; QLabel *summary_, *filter_summary_; QComboBox *sort_, *direction_, *size_;
    void selection_changed() { const auto count = selected_rows().size(); edit_->setEnabled(!stale_ && count == 1); remove_->setEnabled(!stale_ && count > 0); }
};
} // namespace minidb_gui
