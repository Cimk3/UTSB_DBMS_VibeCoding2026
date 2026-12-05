#include "internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <limits>
#include <mutex>

namespace minidb {
namespace {

using internal::Database;
using internal::Expr;
using internal::ExprPtr;
using internal::Statement;
using internal::StmtType;

std::vector<std::uint8_t> wal_record(const std::vector<std::uint8_t>& payload) {
    if (payload.size() > 1024ULL * 1024ULL * 1024ULL) throw DbError("Database snapshot exceeds 1 GiB limit");
    std::vector<std::uint8_t> record(20 + payload.size());
    std::memcpy(record.data(), "MWAL0001", 8);
    const std::uint64_t size = payload.size();
    const auto checksum = DiskManager::checksum(payload.data(), payload.size());
    std::memcpy(record.data() + 8, &size, 8);
    std::memcpy(record.data() + 16, &checksum, 4);
    std::memcpy(record.data() + 20, payload.data(), payload.size());
    return record;
}

void append_wal(const Database& database, const std::vector<std::uint8_t>& record) {
    const auto path = database.directory / "wal.log";
    const auto old_size = std::filesystem::exists(path) ? std::filesystem::file_size(path) : 0;
    try {
        {
            std::ofstream out(path, std::ios::binary | std::ios::app);
            if (!out) throw DbError("Cannot open write-ahead log");
            out.write(reinterpret_cast<const char*>(record.data()), static_cast<std::streamsize>(record.size()));
            out.flush();
            if (!out) throw DbError("Failed to flush write-ahead log");
        }
        internal::sync_file(path);
    } catch (...) {
        const auto error = std::current_exception();
        try { std::filesystem::resize_file(path, old_size); internal::sync_file(path); }
        catch (...) { throw internal::RecoveryRequired("WAL failure could not be rolled back; close MiniDB and recover before continuing"); }
        std::rethrow_exception(error);
    }
}

std::string commit_database(Database& database, DiskManager& disk) {
    const auto payload = internal::serialize_database(database);
    const auto record = wal_record(payload);
    append_wal(database, record); // Durable WAL is the commit point.
    try {
        disk.write_paged_atomic(database.directory / "catalog.mdb", payload);
        internal::write_file_atomic(database.directory / "wal.log", record);
    } catch (const std::exception&) {
        return " (committed to WAL; checkpoint deferred, check directory permissions/free space)";
    }
    return {};
}

Database load_database(const std::filesystem::path& root, const std::string& name) {
    DiskManager disk;
    internal::validate_identifier(name);
    const auto directory = root / name;
    std::vector<std::uint8_t> payload;
    std::exception_ptr catalog_error;
    try { payload = disk.read_paged(directory / "catalog.mdb"); }
    catch (...) { catalog_error = std::current_exception(); }
    const auto wal = directory / "wal.log";
    if (std::filesystem::exists(wal)) {
        std::ifstream in(wal, std::ios::binary);
        if (!in) throw DbError("Cannot read write-ahead log");
        bool recovered = false;
        std::uintmax_t valid_end = 0;
        const auto length = std::filesystem::file_size(wal);
        while (in) {
            char magic[8];
            if (!in.read(magic, 8)) break;
            std::uint64_t size = 0;
            std::uint32_t checksum = 0;
            if (!in.read(reinterpret_cast<char*>(&size), sizeof(size)) ||
                !in.read(reinterpret_cast<char*>(&checksum), sizeof(checksum))) break;
            if (std::memcmp(magic, "MWAL0001", 8) != 0 || size > 1024ULL * 1024ULL * 1024ULL)
                throw DbError("Invalid write-ahead log record");
            if (size > length - valid_end - 20) break;
            std::vector<std::uint8_t> candidate(static_cast<std::size_t>(size));
            if (!in.read(reinterpret_cast<char*>(candidate.data()), static_cast<std::streamsize>(size))) break;
            if (DiskManager::checksum(candidate.data(), candidate.size()) != checksum)
                throw DbError("Write-ahead log checksum mismatch");
            internal::deserialize_database(candidate, directory);
            payload = std::move(candidate);
            recovered = true;
            valid_end += 20 + size;
        }
        in.close();
        if (valid_end < length) { std::filesystem::resize_file(wal, valid_end); internal::sync_file(wal); }
        if (recovered) {
            catalog_error = nullptr;
            try {
                disk.write_paged_atomic(directory / "catalog.mdb", payload);
                internal::write_file_atomic(wal, wal_record(payload));
            } catch (const std::exception&) { /* Valid committed WAL remains the recovery source. */ }
        }
    }
    if (catalog_error) std::rethrow_exception(catalog_error);
    return internal::deserialize_database(payload, directory);
}

Table& table(Database& database, const std::string& name) {
    auto it = database.tables.find(internal::lower(name));
    if (it == database.tables.end()) throw DbError("Table does not exist: " + name);
    return it->second;
}

Value coerce(Value value, const Column& column) {
    if (value.is_null) { value.type = column.type; return value; }
    if (column.type == DataType::Double && value.type == DataType::Int) {
        value = Value::double_value(static_cast<double>(value.integer));
    }
    if (value.type != column.type) throw DbError("Type mismatch for column " + column.name);
    if (column.type == DataType::VarChar && value.text.size() > column.varchar_length)
        throw DbError("Value exceeds VARCHAR length for column " + column.name);
    return value;
}

std::optional<double> number(const Value& value) {
    if (value.is_null) return std::nullopt;
    if (value.type == DataType::Int) return static_cast<double>(value.integer);
    if (value.type == DataType::Double) return value.floating;
    return std::nullopt;
}

std::optional<int> compare(const Value& lhs, const Value& rhs) {
    if (lhs.is_null || rhs.is_null) return std::nullopt;
    if ((lhs.type == DataType::Int || lhs.type == DataType::Double) &&
        (rhs.type == DataType::Int || rhs.type == DataType::Double)) {
        return internal::compare_numbers(lhs, rhs);
    }
    if (lhs.type != rhs.type) throw DbError("Cannot compare values of different types");
    if (lhs.type == DataType::VarChar) return lhs.text < rhs.text ? -1 : (lhs.text > rhs.text ? 1 : 0);
    if (lhs.type == DataType::Boolean) return lhs.boolean == rhs.boolean ? 0 : (lhs.boolean ? 1 : -1);
    return lhs.integer < rhs.integer ? -1 : (lhs.integer > rhs.integer ? 1 : 0);
}

struct DataRow { std::vector<Value> values; std::int64_t rid{0}; };
struct Relation {
    std::vector<std::string> names;
    std::vector<std::string> labels;
    std::vector<DataType> types;
    std::vector<DataRow> rows;
};

std::int64_t checked_add(std::int64_t l, std::int64_t r) {
    const auto hi = std::numeric_limits<std::int64_t>::max(), lo = std::numeric_limits<std::int64_t>::min();
    if ((r > 0 && l > hi - r) || (r < 0 && l < lo - r)) throw DbError("BIGINT overflow");
    return l + r;
}
std::int64_t checked_sub(std::int64_t l, std::int64_t r) {
    const auto hi = std::numeric_limits<std::int64_t>::max(), lo = std::numeric_limits<std::int64_t>::min();
    if ((r > 0 && l < lo + r) || (r < 0 && l > hi + r)) throw DbError("BIGINT overflow");
    return l - r;
}
std::int64_t checked_mul(std::int64_t l, std::int64_t r) {
    const auto hi = std::numeric_limits<std::int64_t>::max(), lo = std::numeric_limits<std::int64_t>::min();
    if (l != 0 && r != 0 && ((l > 0 && (r > 0 ? l > hi / r : r < lo / l)) ||
                            (l < 0 && (r > 0 ? l < lo / r : l < hi / r)))) throw DbError("BIGINT overflow");
    return l * r;
}

Relation base_relation(const Table& table, const std::string& alias,
                       const std::optional<std::vector<std::int64_t>>& rids = std::nullopt) {
    Relation relation;
    const std::string qualifier = internal::lower(alias.empty() ? table.name : alias);
    for (const auto& column : table.columns) {
        relation.names.push_back(qualifier + "." + internal::lower(column.name));
        relation.labels.push_back(column.name);
        relation.types.push_back(column.type);
    }
    auto append = [&](const Row& row) {
        DataRow data; data.values = row.values; data.rid = row.rid; relation.rows.push_back(std::move(data));
    };
    if (rids) {
        for (auto rid : *rids) {
            auto it = table.rid_positions.find(rid);
            if (it != table.rid_positions.end()) append(table.rows.at(it->second));
        }
    } else for (const auto& row : table.rows) append(row);
    return relation;
}

int resolve_column(const Relation& relation, const std::string& name) {
    const auto wanted = internal::lower(name);
    if (wanted.find('.') != std::string::npos) {
        for (std::size_t i = 0; i < relation.names.size(); ++i) if (relation.names[i] == wanted) return static_cast<int>(i);
        throw DbError("Unknown column: " + name);
    }
    int found = -1;
    for (std::size_t i = 0; i < relation.names.size(); ++i) {
        const auto& candidate = relation.names[i];
        const auto short_name = candidate.substr(candidate.find('.') + 1);
        if (candidate == wanted || short_name == wanted) {
            if (found >= 0) throw DbError("Ambiguous column: " + name);
            found = static_cast<int>(i);
        }
    }
    if (found < 0) throw DbError("Unknown column: " + name);
    return found;
}

bool contains_aggregate(const ExprPtr& expr) {
    if (!expr) return false;
    if (expr->kind == Expr::Kind::Function) {
        static const std::set<std::string> functions = {"COUNT","SUM","AVG","MIN","MAX"};
        if (functions.count(expr->name)) return true;
    }
    if (contains_aggregate(expr->left) || contains_aggregate(expr->right)) return true;
    return std::any_of(expr->args.begin(), expr->args.end(), [](const ExprPtr& arg) { return contains_aggregate(arg); });
}

std::optional<DataType> bind_expr(const ExprPtr& expr, const Relation& relation, bool aggregates) {
    if (!expr) return std::nullopt;
    auto numeric = [](std::optional<DataType> t) { return !t || *t == DataType::Int || *t == DataType::Double; };
    auto boolean = [](std::optional<DataType> t) { return !t || *t == DataType::Boolean; };
    if (expr->kind == Expr::Kind::Literal) return expr->literal.is_null ? std::nullopt : std::optional<DataType>(expr->literal.type);
    if (expr->kind == Expr::Kind::Column) return relation.types.at(static_cast<std::size_t>(resolve_column(relation, expr->name)));
    if (expr->kind == Expr::Kind::Star) throw DbError("Unexpected '*' in expression");
    if (expr->kind == Expr::Kind::Function) {
        static const std::set<std::string> supported = {"COUNT", "SUM", "AVG", "MIN", "MAX"};
        if (!supported.count(expr->name)) throw DbError("Unknown function: " + expr->name);
        if (!aggregates) throw DbError("Aggregate function is not allowed in this context");
        if (expr->args.size() != 1) throw DbError(expr->name + " expects one argument");
        if (expr->name == "COUNT" && expr->args[0]->kind == Expr::Kind::Star) return DataType::Int;
        const auto arg = bind_expr(expr->args[0], relation, false);
        if (expr->name == "COUNT") return DataType::Int;
        if (expr->name == "MIN" || expr->name == "MAX") return arg;
        if (!numeric(arg)) throw DbError(expr->name + " requires numeric values");
        return expr->name == "AVG" ? std::optional<DataType>(DataType::Double) : arg;
    }
    const auto left = bind_expr(expr->left, relation, aggregates);
    if (expr->kind == Expr::Kind::Unary) {
        if (expr->op == "IS NULL" || expr->op == "IS NOT NULL") return DataType::Boolean;
        if (expr->op == "NOT") {
            if (!boolean(left)) throw DbError("NOT requires a boolean value");
            return DataType::Boolean;
        }
        if (!numeric(left)) throw DbError("Unary arithmetic requires numeric values");
        return left;
    }
    const auto right = bind_expr(expr->right, relation, aggregates);
    if (expr->op == "AND" || expr->op == "OR") {
        if (!boolean(left) || !boolean(right)) throw DbError("Logical operator requires boolean values");
        return DataType::Boolean;
    }
    if (expr->op == "+" || expr->op == "-" || expr->op == "*" || expr->op == "/") {
        if (!numeric(left) || !numeric(right)) throw DbError("Arithmetic requires numeric values");
        return expr->op == "/" || left == DataType::Double || right == DataType::Double ? DataType::Double : DataType::Int;
    }
    if (left && right && left != right && !(numeric(left) && numeric(right))) throw DbError("Cannot compare values of different types");
    return DataType::Boolean;
}

void bind_predicate(const ExprPtr& expr, const Relation& relation, bool aggregates = false) {
    const auto type = bind_expr(expr, relation, aggregates);
    if (type && *type != DataType::Boolean) throw DbError("WHERE/HAVING/ON requires a boolean expression");
}

std::string bound_key(const ExprPtr& expr, const Relation& relation) {
    if (!expr) return "";
    if (expr->kind == Expr::Kind::Column) return "C" + std::to_string(resolve_column(relation, expr->name));
    if (expr->kind == Expr::Kind::Literal) return "L" + expr->literal.key();
    std::string result = std::to_string(static_cast<int>(expr->kind)) + expr->op + expr->name;
    auto append = [&](const ExprPtr& arg) { const auto key = bound_key(arg, relation); result += std::to_string(key.size()) + ":" + key; };
    append(expr->left); append(expr->right);
    for (const auto& arg : expr->args) append(arg);
    return result;
}

bool group_safe(const ExprPtr& expr, const Relation& relation, const std::set<std::string>& groups) {
    if (!expr || expr->kind == Expr::Kind::Literal || groups.count(bound_key(expr, relation))) return true;
    if (expr->kind == Expr::Kind::Function) return true; // bind_expr has validated aggregate arguments.
    if (expr->kind == Expr::Kind::Column || expr->kind == Expr::Kind::Star) return false;
    return group_safe(expr->left, relation, groups) && group_safe(expr->right, relation, groups);
}

Value eval(const ExprPtr& expr, const Relation& relation, const DataRow& row,
           const std::vector<const DataRow*>* group = nullptr);

Value eval_function(const ExprPtr& expr, const Relation& relation,
                    const std::vector<const DataRow*>* group) {
    if (!group) throw DbError("Aggregate function is not allowed in this context");
    const auto& function = expr->name;
    static const std::set<std::string> supported = {"COUNT","SUM","AVG","MIN","MAX"};
    if (!supported.count(function)) throw DbError("Unknown function: " + function);
    if (expr->args.size() != 1) throw DbError(function + " expects one argument");
    if (function == "COUNT" && expr->args[0]->kind == Expr::Kind::Star)
        return Value::integer_value(static_cast<std::int64_t>(group->size()));
    std::vector<Value> values;
    for (const auto* item : *group) {
        auto value = eval(expr->args[0], relation, *item);
        if (!value.is_null) values.push_back(std::move(value));
    }
    if (function == "COUNT") return Value::integer_value(static_cast<std::int64_t>(values.size()));
    if (values.empty()) return Value::null(function == "AVG" || function == "SUM" ? DataType::Double : DataType::Int);
    if (function == "MIN" || function == "MAX") {
        Value result = values.front();
        for (const auto& value : values) {
            const int cmp = *compare(value, result);
            if ((function == "MIN" && cmp < 0) || (function == "MAX" && cmp > 0)) result = value;
        }
        return result;
    }
    const bool floating = std::any_of(values.begin(), values.end(), [](const Value& v) { return v.type == DataType::Double; });
    double sum = 0;
    std::int64_t integer_sum = 0;
    for (const auto& value : values) {
        if (!number(value)) throw DbError(function + " requires numeric values");
        sum += *number(value);
        if (function == "SUM" && !floating) integer_sum = checked_add(integer_sum, value.integer);
    }
    if (function == "AVG") return Value::double_value(sum / static_cast<double>(values.size()));
    if (floating) return Value::double_value(sum);
    return Value::integer_value(integer_sum);
}

Value eval(const ExprPtr& expr, const Relation& relation, const DataRow& row,
           const std::vector<const DataRow*>* group) {
    if (!expr) throw DbError("Missing expression");
    switch (expr->kind) {
        case Expr::Kind::Literal: return expr->literal;
        case Expr::Kind::Column: return row.values.at(static_cast<std::size_t>(resolve_column(relation, expr->name)));
        case Expr::Kind::Function: return eval_function(expr, relation, group);
        case Expr::Kind::Star: throw DbError("'*' is only valid as SELECT * or COUNT(*)");
        case Expr::Kind::Unary: {
            if (expr->op == "IS NULL" || expr->op == "IS NOT NULL") {
                const bool is_null = eval(expr->left, relation, row, group).is_null;
                return Value::boolean_value(expr->op == "IS NULL" ? is_null : !is_null);
            }
            auto value = eval(expr->left, relation, row, group);
            if (expr->op == "NOT") {
                if (value.is_null) return Value::null(DataType::Boolean);
                if (value.type != DataType::Boolean) throw DbError("NOT requires a boolean value");
                return Value::boolean_value(!value.boolean);
            }
            if (expr->op == "+") {
                if (!value.is_null && !number(value)) throw DbError("Unary plus requires a numeric value");
                return value;
            }
            if (value.is_null) return value;
            if (value.type == DataType::Int) return Value::integer_value(checked_sub(0, value.integer));
            if (value.type == DataType::Double) return Value::double_value(-value.floating);
            throw DbError("Unary minus requires a numeric value");
        }
        case Expr::Kind::Binary: break;
    }
    if (expr->op == "AND" || expr->op == "OR") {
        auto left = eval(expr->left, relation, row, group), right = eval(expr->right, relation, row, group);
        auto boolean = [](const Value& value) -> std::optional<bool> {
            if (value.is_null) return std::nullopt;
            if (value.type != DataType::Boolean) throw DbError("Logical operator requires boolean values");
            return value.boolean;
        };
        const auto l = boolean(left), r = boolean(right);
        if (expr->op == "AND") {
            if ((l && !*l) || (r && !*r)) return Value::boolean_value(false);
            if (!l || !r) return Value::null(DataType::Boolean);
            return Value::boolean_value(true);
        }
        if ((l && *l) || (r && *r)) return Value::boolean_value(true);
        if (!l || !r) return Value::null(DataType::Boolean);
        return Value::boolean_value(false);
    }
    auto left = eval(expr->left, relation, row, group), right = eval(expr->right, relation, row, group);
    if (expr->op == "+" || expr->op == "-" || expr->op == "*" || expr->op == "/") {
        if (left.is_null || right.is_null) return Value::null(DataType::Double);
        if (!number(left) || !number(right)) throw DbError("Arithmetic requires numeric values");
        if (expr->op == "/" && *number(right) == 0) throw DbError("Division by zero");
        const bool floating = left.type == DataType::Double || right.type == DataType::Double || expr->op == "/";
        if (floating) {
            const double l = *number(left), r = *number(right);
            if (expr->op == "+") return Value::double_value(l + r);
            if (expr->op == "-") return Value::double_value(l - r);
            if (expr->op == "*") return Value::double_value(l * r);
            return Value::double_value(l / r);
        }
        const auto l = left.integer, r = right.integer;
        if (expr->op == "+") return Value::integer_value(checked_add(l, r));
        if (expr->op == "-") return Value::integer_value(checked_sub(l, r));
        return Value::integer_value(checked_mul(l, r));
    }
    const auto cmp = compare(left, right);
    if (!cmp) return Value::null(DataType::Boolean);
    if (expr->op == "=") return Value::boolean_value(*cmp == 0);
    if (expr->op == "<>" || expr->op == "!=") return Value::boolean_value(*cmp != 0);
    if (expr->op == "<") return Value::boolean_value(*cmp < 0);
    if (expr->op == "<=") return Value::boolean_value(*cmp <= 0);
    if (expr->op == ">") return Value::boolean_value(*cmp > 0);
    if (expr->op == ">=") return Value::boolean_value(*cmp >= 0);
    throw DbError("Unknown binary operator: " + expr->op);
}

bool predicate(const ExprPtr& expr, const Relation& relation, const DataRow& row,
               const std::vector<const DataRow*>* group = nullptr) {
    if (!expr) return true;
    const auto value = eval(expr, relation, row, group);
    if (value.is_null) return false;
    if (value.type != DataType::Boolean) throw DbError("WHERE/HAVING/ON requires a boolean expression");
    return value.boolean;
}

Relation join(Relation left, const Relation& right, const ExprPtr& on, bool left_outer) {
    Relation output;
    output.names = left.names;
    output.labels = left.labels;
    for (const auto& name : right.names) {
        if (std::find(output.names.begin(), output.names.end(), name) != output.names.end())
            throw DbError("Duplicate table alias in join: " + name);
        output.names.push_back(name);
    }
    output.labels.insert(output.labels.end(), right.labels.begin(), right.labels.end());
    output.types = left.types;
    output.types.insert(output.types.end(), right.types.begin(), right.types.end());
    bind_predicate(on, output);
    for (const auto& l : left.rows) {
        bool matched = false;
        for (const auto& r : right.rows) {
            DataRow combined; combined.values = l.values; combined.values.insert(combined.values.end(), r.values.begin(), r.values.end());
            if (predicate(on, output, combined)) { output.rows.push_back(std::move(combined)); matched = true; }
        }
        if (left_outer && !matched) {
            DataRow combined = l;
            for (auto type : right.types) combined.values.push_back(Value::null(type));
            output.rows.push_back(std::move(combined));
        }
    }
    return output;
}

std::string expression_label(const ExprPtr& expr) {
    if (!expr) return "expression";
    if (expr->kind == Expr::Kind::Column || expr->kind == Expr::Kind::Function) return expr->name;
    if (expr->kind == Expr::Kind::Star) return "*";
    return "expression";
}

QueryResult select(Database& database, const Statement& stmt) {
    auto& from = table(database, stmt.table);
    std::optional<std::vector<std::int64_t>> candidate_rids;
    if (stmt.joins.empty() && stmt.where && stmt.where->kind == Expr::Kind::Binary && stmt.where->op == "=" &&
        stmt.where->left->kind == Expr::Kind::Column && stmt.where->right->kind == Expr::Kind::Literal) {
        const auto column = from.column_index(stmt.where->left->name);
        if (column >= 0) {
            for (const auto& [name, index] : from.indexes) {
                (void)name;
                if (from.column_index(index.column) == column &&
                    stmt.where->right->literal.type == from.columns[static_cast<std::size_t>(column)].type) {
                    candidate_rids = index.tree.find(stmt.where->right->literal.key());
                    break;
                }
            }
        }
    }
    Relation relation = base_relation(from, stmt.alias, candidate_rids);
    for (const auto& join_def : stmt.joins) {
        auto& right_table = table(database, join_def.table);
        relation = join(std::move(relation), base_relation(right_table, join_def.alias), join_def.on, join_def.left);
    }
    bind_predicate(stmt.where, relation);
    bool aggregate = !stmt.group_by.empty() || contains_aggregate(stmt.having);
    for (const auto& item : stmt.items) aggregate = aggregate || contains_aggregate(item.expr);
    for (const auto& order : stmt.order_by) aggregate = aggregate || contains_aggregate(order.expr);
    if (stmt.having && !aggregate) throw DbError("HAVING requires grouping or aggregation");
    std::set<std::string> group_keys;
    for (const auto& expr : stmt.group_by) { bind_expr(expr, relation, false); group_keys.insert(bound_key(expr, relation)); }
    std::map<std::string, ExprPtr> aliases;
    for (const auto& item : stmt.items) {
        if (!item.alias.empty() && !aliases.emplace(internal::lower(item.alias), item.expr).second) throw DbError("Duplicate output alias: " + item.alias);
        if (item.expr->kind == Expr::Kind::Star) {
            if (aggregate) {
                for (std::size_t c = 0; c < relation.names.size(); ++c)
                    if (!group_keys.count("C" + std::to_string(c))) throw DbError("SELECT * contains ungrouped columns");
            }
        } else {
            bind_expr(item.expr, relation, true);
            if (aggregate && !group_safe(item.expr, relation, group_keys)) throw DbError("Selected expression must appear in GROUP BY or an aggregate");
        }
    }
    bind_predicate(stmt.having, relation, true);
    if (aggregate && !group_safe(stmt.having, relation, group_keys)) throw DbError("HAVING contains ungrouped columns");
    for (const auto& order : stmt.order_by) {
        auto expr = order.expr;
        if (expr->kind == Expr::Kind::Column && aliases.count(internal::lower(expr->name))) expr = aliases.at(internal::lower(expr->name));
        bind_expr(expr, relation, true);
        if (aggregate && !group_safe(expr, relation, group_keys)) throw DbError("ORDER BY contains ungrouped columns");
    }
    Relation filtered; filtered.names = relation.names; filtered.labels = relation.labels; filtered.types = relation.types;
    for (const auto& row : relation.rows) if (predicate(stmt.where, relation, row)) filtered.rows.push_back(row);
    relation = std::move(filtered);

    struct OutputRow { std::vector<Value> values; std::vector<Value> order; };
    std::vector<OutputRow> output;
    QueryResult result;
    for (const auto& item : stmt.items) {
        if (item.expr->kind == Expr::Kind::Star) {
            result.columns.insert(result.columns.end(), relation.labels.begin(), relation.labels.end());
        } else result.columns.push_back(item.alias.empty() ? expression_label(item.expr) : item.alias);
    }
    auto project = [&](const DataRow& row, const std::vector<const DataRow*>* group) {
        OutputRow out;
        for (const auto& item : stmt.items) {
            if (item.expr->kind == Expr::Kind::Star) out.values.insert(out.values.end(), row.values.begin(), row.values.end());
            else out.values.push_back(eval(item.expr, relation, row, group));
        }
        for (const auto& order : stmt.order_by) {
            if (order.expr->kind == Expr::Kind::Column) {
                int alias_index = -1;
                std::size_t slot = 0;
                for (const auto& item : stmt.items) {
                    if (!item.alias.empty() && internal::lower(item.alias) == internal::lower(order.expr->name)) alias_index = static_cast<int>(slot);
                    slot += item.expr->kind == Expr::Kind::Star ? relation.names.size() : 1;
                }
                if (alias_index >= 0) out.order.push_back(out.values.at(static_cast<std::size_t>(alias_index)));
                else out.order.push_back(eval(order.expr, relation, row, group));
            } else out.order.push_back(eval(order.expr, relation, row, group));
        }
        output.push_back(std::move(out));
    };

    if (!aggregate) {
        for (const auto& row : relation.rows) project(row, nullptr);
    } else {
        std::map<std::string, std::vector<const DataRow*>> groups;
        std::vector<std::string> group_order;
        if (stmt.group_by.empty()) {
            std::vector<const DataRow*> rows;
            for (const auto& row : relation.rows) rows.push_back(&row);
            groups[""] = std::move(rows); group_order.push_back("");
        } else {
            for (const auto& row : relation.rows) {
                std::string key;
                for (const auto& expr : stmt.group_by) {
                    const auto part = eval(expr, relation, row).key();
                    key += std::to_string(part.size()) + ":" + part;
                }
                if (!groups.count(key)) group_order.push_back(key);
                groups[key].push_back(&row);
            }
        }
        for (const auto& key : group_order) {
            auto& group = groups[key];
            if (group.empty()) {
                DataRow empty; empty.values.resize(relation.names.size());
                if (predicate(stmt.having, relation, empty, &group)) project(empty, &group);
            } else if (predicate(stmt.having, relation, *group.front(), &group)) project(*group.front(), &group);
        }
    }

    if (!stmt.order_by.empty()) {
        std::stable_sort(output.begin(), output.end(), [&](const OutputRow& lhs, const OutputRow& rhs) {
            for (std::size_t i = 0; i < stmt.order_by.size(); ++i) {
                if (lhs.order[i].is_null != rhs.order[i].is_null)
                    return stmt.order_by[i].descending ? !lhs.order[i].is_null : lhs.order[i].is_null;
                const auto cmp = compare(lhs.order[i], rhs.order[i]);
                if (!cmp) continue;
                if (*cmp != 0) return stmt.order_by[i].descending ? *cmp > 0 : *cmp < 0;
            }
            return false;
        });
    }
    const std::size_t begin = std::min<std::size_t>(static_cast<std::size_t>(stmt.offset), output.size());
    const std::size_t end = stmt.limit < 0 ? output.size() : std::min(output.size(), begin + static_cast<std::size_t>(stmt.limit));
    for (std::size_t i = begin; i < end; ++i) result.rows.push_back(std::move(output[i].values));
    return result;
}

void validate_constraints(Database& database) {
    for (const auto& [table_key, current] : database.tables) {
        (void)table_key;
        if (std::count_if(current.columns.begin(), current.columns.end(), [](const Column& c) { return c.primary_key; }) > 1)
            throw DbError("Only one single-column PRIMARY KEY is supported");
        for (std::size_t c = 0; c < current.columns.size(); ++c) {
            const auto& column = current.columns[c];
            if (!column.references_table.empty()) {
                const auto& parent = table(database, column.references_table);
                const int target = parent.column_index(column.references_column);
                if (target < 0) throw DbError("Referenced column does not exist: " + column.references_column);
                const auto& parent_column = parent.columns[static_cast<std::size_t>(target)];
                if (parent_column.type != column.type) throw DbError("FOREIGN KEY column types must match");
                bool unique = parent_column.primary_key || parent_column.unique;
                for (const auto& [key, index] : parent.indexes) {
                    (void)key;
                    unique = unique || (index.unique && parent.column_index(index.column) == target);
                }
                if (!unique) throw DbError("FOREIGN KEY must reference a PRIMARY KEY or UNIQUE column");
            }
            std::set<std::string> unique_values;
            for (const auto& row : current.rows) {
                const auto& value = row.values.at(c);
                if ((column.not_null || column.primary_key) && value.is_null)
                    throw DbError("NOT NULL constraint violated: " + current.name + "." + column.name);
                if ((column.unique || column.primary_key) && !value.is_null && !unique_values.insert(value.key()).second)
                    throw DbError("UNIQUE constraint violated: " + current.name + "." + column.name);
                if (!column.references_table.empty() && !value.is_null) {
                    auto referenced = database.tables.find(internal::lower(column.references_table));
                    if (referenced == database.tables.end()) throw DbError("Referenced table does not exist: " + column.references_table);
                    const int ref_col = referenced->second.column_index(column.references_column);
                    if (ref_col < 0) throw DbError("Referenced column does not exist: " + column.references_column);
                    bool found = false;
                    for (const auto& ref_row : referenced->second.rows)
                        if (compare(value, ref_row.values.at(static_cast<std::size_t>(ref_col))) == std::optional<int>(0)) { found = true; break; }
                    if (!found) throw DbError("FOREIGN KEY constraint violated: " + current.name + "." + column.name);
                }
            }
        }
        for (const auto& [index_key, index] : current.indexes) {
            (void)index_key;
            if (!index.unique) continue;
            const int column = current.column_index(index.column);
            if (column < 0) throw DbError("Index refers to a missing column: " + index.name);
            std::set<std::string> values;
            for (const auto& row : current.rows) {
                const auto& value = row.values.at(static_cast<std::size_t>(column));
                if (!value.is_null && !values.insert(value.key()).second)
                    throw DbError("UNIQUE index constraint violated: " + index.name);
            }
        }
    }
}

void create_index(Table& current, const std::string& name, const std::string& column, bool unique, bool owned = false) {
    internal::validate_identifier(name);
    const auto key = internal::lower(name);
    if (current.indexes.count(key)) throw DbError("Index already exists: " + name);
    if (current.column_index(column) < 0) throw DbError("Unknown index column: " + column);
    current.indexes.emplace(key, Index{name, column, unique, BPlusTree{}, owned});
}

} // namespace

struct Engine::Impl {
    explicit Impl(std::filesystem::path root) : root(std::move(root)) {}
    std::filesystem::path root;
    std::shared_ptr<void> directory_lock;
    mutable std::recursive_mutex mutex;
    std::map<std::string, std::uint64_t> revisions;
    std::map<std::string, const void*> transactions;
    std::map<std::string, std::size_t> users;
    bool recovery_required{false};
};

Engine::Engine(std::filesystem::path data_root) : impl_(std::make_unique<Impl>(std::filesystem::absolute(data_root))) {
    std::filesystem::create_directories(impl_->root);
    impl_->root = std::filesystem::canonical(impl_->root);
    impl_->directory_lock = internal::lock_directory(impl_->root);
}
Engine::~Engine() = default;
const std::filesystem::path& Engine::data_root() const { return impl_->root; }
std::vector<std::string> Engine::list_databases() const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(impl_->root))
        if (entry.is_directory() && (std::filesystem::exists(entry.path() / "catalog.mdb") || std::filesystem::exists(entry.path() / "wal.log"))) names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());
    return names;
}
void Engine::create_database(const std::string& name) {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    if (impl_->recovery_required) throw DbError("Engine requires recovery; close and reopen MiniDB");
    internal::validate_identifier(name);
    const auto directory = impl_->root / name;
    if (std::filesystem::exists(directory)) throw DbError("Database directory already exists: " + name);
    Database database; database.name = name; database.directory = directory;
    DiskManager disk; disk.write_paged_atomic(directory / "catalog.mdb", internal::serialize_database(database));
    std::ofstream(directory / "wal.log", std::ios::binary).close();
    internal::sync_file(directory / "wal.log");
}
void Engine::drop_database(const std::string& name) {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    if (impl_->recovery_required) throw DbError("Engine requires recovery; close and reopen MiniDB");
    internal::validate_identifier(name);
    if (impl_->users[internal::lower(name)] != 0) throw DbError("Cannot drop a database selected by a session");
    const auto directory = impl_->root / name;
    if (!std::filesystem::exists(directory / "catalog.mdb") && !std::filesystem::exists(directory / "wal.log")) throw DbError("Database does not exist: " + name);
    std::filesystem::remove_all(directory);
}

struct Session::Impl {
    explicit Impl(Engine& engine) : engine(engine) {}
    ~Impl() {
        std::lock_guard<std::recursive_mutex> lock(engine.impl_->mutex);
        if (has_database) {
            const auto key = internal::lower(database.name);
            --engine.impl_->users[key];
            if (transaction) engine.impl_->transactions.erase(key);
        }
    }
    Engine& engine;
    Database database;
    bool has_database{false};
    bool transaction{false};
    std::vector<std::uint8_t> transaction_before;
    DiskManager disk;
    std::uint64_t revision{0};

    void require_database() { if (!has_database) throw DbError("No database selected; execute USE <database> first"); }
    void use(const std::string& name) {
        internal::validate_identifier(name);
        const auto key = internal::lower(name);
        check_owner(key);
        auto loaded = load_database(engine.data_root(), name);
        validate_constraints(loaded);
        if (has_database) --engine.impl_->users[internal::lower(database.name)];
        database = std::move(loaded); has_database = true;
        ++engine.impl_->users[key]; revision = engine.impl_->revisions[key];
    }
    void check_owner(const std::string& key) {
        const auto it = engine.impl_->transactions.find(key);
        if (it != engine.impl_->transactions.end() && it->second != this) throw DbError("Database is busy with another session's transaction");
    }
    void refresh() {
        if (!has_database) return;
        const auto key = internal::lower(database.name);
        check_owner(key);
        if (!transaction && revision != engine.impl_->revisions[key]) {
            database = load_database(engine.data_root(), database.name);
            revision = engine.impl_->revisions[key];
        }
    }
    void committed() { revision = ++engine.impl_->revisions[internal::lower(database.name)]; }
    std::string commit() {
        try { return commit_database(database, disk); }
        catch (const internal::RecoveryRequired&) { engine.impl_->recovery_required = true; throw; }
    }
    bool modifies(const Statement& stmt) const {
        return stmt.type == StmtType::CreateTable || stmt.type == StmtType::DropTable ||
               stmt.type == StmtType::CreateIndex || stmt.type == StmtType::DropIndex ||
               stmt.type == StmtType::Insert || stmt.type == StmtType::Update || stmt.type == StmtType::Delete;
    }
    QueryResult dispatch(const Statement& stmt) {
        QueryResult result;
        switch (stmt.type) {
            case StmtType::CreateDatabase: engine.create_database(stmt.name); result.message = "Database created"; return result;
            case StmtType::DropDatabase:
                if (has_database && internal::lower(database.name) == internal::lower(stmt.name)) throw DbError("Cannot drop the currently selected database");
                engine.drop_database(stmt.name); result.message = "Database dropped"; return result;
            case StmtType::Use: use(stmt.name); result.message = "Using database " + database.name; return result;
            case StmtType::ShowDatabases:
                result.columns = {"Database"}; for (const auto& name : engine.list_databases()) result.rows.push_back({Value::string_value(name)}); return result;
            case StmtType::ShowTables:
                require_database(); result.columns = {"Table"}; for (const auto& [name, item] : database.tables) { (void)name; result.rows.push_back({Value::string_value(item.name)}); } return result;
            case StmtType::Describe: return describe(stmt.table);
            case StmtType::ShowIndexes: {
                require_database(); auto& current = table(database, stmt.table); result.columns = {"Index", "Column", "Unique"};
                for (const auto& [name, index] : current.indexes) { (void)name; result.rows.push_back({Value::string_value(index.name), Value::string_value(index.column), Value::boolean_value(index.unique)}); }
                return result;
            }
            case StmtType::CreateTable: {
                require_database(); if (database.tables.count(internal::lower(stmt.table))) throw DbError("Table already exists: " + stmt.table);
                Table current; current.name = stmt.table; current.columns = stmt.columns;
                std::set<std::string> names;
                for (const auto& column : current.columns) if (!names.insert(internal::lower(column.name)).second) throw DbError("Duplicate column: " + column.name);
                database.tables.emplace(internal::lower(current.name), std::move(current));
                auto& inserted = table(database, stmt.table);
                for (const auto& column : inserted.columns) if (column.primary_key || column.unique) {
                    const std::string index_name = column.primary_key ? "pk_" + internal::lower(inserted.name) : "uq_" + internal::lower(inserted.name) + "_" + internal::lower(column.name);
                    create_index(inserted, index_name, column.name, true, true);
                }
                result.message = "Table created"; return result;
            }
            case StmtType::DropTable:
                require_database(); if (!database.tables.erase(internal::lower(stmt.table))) throw DbError("Table does not exist: " + stmt.table);
                result.message = "Table dropped"; return result;
            case StmtType::CreateIndex:
                require_database(); create_index(table(database, stmt.table), stmt.name, stmt.extra, stmt.flag); result.message = "Index created"; return result;
            case StmtType::DropIndex: {
                require_database();
                if (!stmt.table.empty()) {
                    auto& current = table(database, stmt.table);
                    auto it = current.indexes.find(internal::lower(stmt.name));
                    if (it == current.indexes.end()) throw DbError("Index does not exist: " + stmt.name);
                    if (it->second.constraint_owned) throw DbError("Constraint-owned indexes cannot be dropped directly");
                    current.indexes.erase(it);
                } else {
                    bool found = false;
                    for (auto& [name, current] : database.tables) { (void)name; auto it = current.indexes.find(internal::lower(stmt.name)); if (it != current.indexes.end()) {
                        if (it->second.constraint_owned) throw DbError("Constraint-owned indexes cannot be dropped directly");
                        current.indexes.erase(it); found = true; break;
                    } }
                    if (!found) throw DbError("Index does not exist: " + stmt.name);
                }
                result.message = "Index dropped"; return result;
            }
            case StmtType::Insert: return insert(stmt);
            case StmtType::Update: return update(stmt);
            case StmtType::Delete: return remove(stmt);
            case StmtType::Select: require_database(); return select(database, stmt);
            default: throw DbError("Statement is not dispatched here");
        }
    }
    QueryResult describe(const std::string& table_name) {
        require_database(); const auto& current = table(database, table_name); QueryResult result;
        result.columns = {"Field", "Type", "Null", "Key", "References"};
        for (const auto& column : current.columns) {
            const std::string type = internal::data_type_name(column.type) + (column.type == DataType::VarChar ? "(" + std::to_string(column.varchar_length) + ")" : "");
            const std::string key = column.primary_key ? "PRI" : (column.unique ? "UNI" : "");
            const std::string reference = column.references_table.empty() ? "" : column.references_table + "." + column.references_column;
            result.rows.push_back({Value::string_value(column.name), Value::string_value(type), Value::string_value(column.not_null ? "NO" : "YES"),
                                   Value::string_value(key), Value::string_value(reference)});
        }
        return result;
    }
    QueryResult insert(const Statement& stmt) {
        require_database(); auto& current = table(database, stmt.table); TableHeap heap(current); Relation empty; DataRow no_row;
        std::vector<int> mapping;
        if (stmt.column_names.empty()) for (std::size_t i = 0; i < current.columns.size(); ++i) mapping.push_back(static_cast<int>(i));
        else for (const auto& name : stmt.column_names) { const int index = current.column_index(name); if (index < 0) throw DbError("Unknown insert column: " + name); mapping.push_back(index); }
        auto distinct_mapping = mapping;
        std::sort(distinct_mapping.begin(), distinct_mapping.end());
        if (std::adjacent_find(distinct_mapping.begin(), distinct_mapping.end()) != distinct_mapping.end())
            throw DbError("A column may appear only once in the INSERT column list");
        for (const auto& expressions : stmt.values) {
            if (expressions.size() != mapping.size()) throw DbError("INSERT column/value count mismatch");
            std::vector<Value> values; for (const auto& column : current.columns) values.push_back(Value::null(column.type));
            for (std::size_t i = 0; i < expressions.size(); ++i) values[static_cast<std::size_t>(mapping[i])] = coerce(eval(expressions[i], empty, no_row), current.columns[static_cast<std::size_t>(mapping[i])]);
            heap.insert(std::move(values));
        }
        QueryResult result; result.affected_rows = stmt.values.size(); result.message = std::to_string(result.affected_rows) + " row(s) inserted"; return result;
    }
    QueryResult update(const Statement& stmt) {
        require_database(); auto& current = table(database, stmt.table); auto relation = base_relation(current, "");
        bind_predicate(stmt.where, relation);
        std::set<std::string> assigned;
        for (const auto& [name, expression] : stmt.assignments) {
            if (current.column_index(name) < 0) throw DbError("Unknown update column: " + name);
            if (!assigned.insert(internal::lower(name)).second) throw DbError("Duplicate UPDATE assignment: " + name);
            bind_expr(expression, relation, false);
        }
        QueryResult result;
        for (std::size_t r = 0; r < current.rows.size(); ++r) {
            if (!predicate(stmt.where, relation, relation.rows[r])) continue;
            auto values = current.rows[r].values;
            for (const auto& [name, expression] : stmt.assignments) {
                const int c = current.column_index(name); if (c < 0) throw DbError("Unknown update column: " + name);
                values[static_cast<std::size_t>(c)] = coerce(eval(expression, relation, relation.rows[r]), current.columns[static_cast<std::size_t>(c)]);
            }
            current.rows[r].values = std::move(values); ++result.affected_rows;
        }
        result.message = std::to_string(result.affected_rows) + " row(s) updated"; return result;
    }
    QueryResult remove(const Statement& stmt) {
        require_database(); auto& current = table(database, stmt.table); auto relation = base_relation(current, "");
        bind_predicate(stmt.where, relation);
        std::vector<std::int64_t> remove_rids;
        for (std::size_t r = 0; r < current.rows.size(); ++r) if (predicate(stmt.where, relation, relation.rows[r])) remove_rids.push_back(current.rows[r].rid);
        TableHeap heap(current); for (auto rid : remove_rids) heap.remove(rid);
        QueryResult result; result.affected_rows = remove_rids.size(); result.message = std::to_string(result.affected_rows) + " row(s) deleted"; return result;
    }
    QueryResult execute(const std::string& sql) {
        std::lock_guard<std::recursive_mutex> lock(engine.impl_->mutex);
        if (engine.impl_->recovery_required) throw DbError("Engine requires recovery; close and reopen MiniDB");
        const auto start = std::chrono::steady_clock::now();
        auto stmt = internal::parse_statement(sql);
        refresh();
        if (stmt.type == StmtType::Begin) {
            require_database(); if (transaction) throw DbError("A transaction is already active");
            transaction_before = internal::serialize_database(database); transaction = true;
            engine.impl_->transactions[internal::lower(database.name)] = this;
            QueryResult result; result.message = "Transaction started"; return result;
        }
        if (stmt.type == StmtType::Commit) {
            if (!transaction) throw DbError("No active transaction");
            const auto warning = commit();
            committed(); transaction = false; transaction_before.clear();
            engine.impl_->transactions.erase(internal::lower(database.name));
            QueryResult result; result.message = "Transaction committed" + warning; return result;
        }
        if (stmt.type == StmtType::Rollback) {
            if (!transaction) throw DbError("No active transaction");
            database = internal::deserialize_database(transaction_before, database.directory); transaction = false; transaction_before.clear();
            engine.impl_->transactions.erase(internal::lower(database.name));
            QueryResult result; result.message = "Transaction rolled back"; return result;
        }
        if (transaction && (stmt.type == StmtType::CreateDatabase || stmt.type == StmtType::DropDatabase || stmt.type == StmtType::Use))
            throw DbError("USE and database-level DDL are not allowed inside a transaction");
        const bool write = modifies(stmt);
        if (write) return mutate([&] { return dispatch(stmt); });
        auto result = dispatch(stmt);
        result.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return result;
    }
    QueryResult mutate(const std::function<QueryResult()>& action) {
        std::lock_guard<std::recursive_mutex> lock(engine.impl_->mutex);
        if (engine.impl_->recovery_required) throw DbError("Engine requires recovery; close and reopen MiniDB");
        const auto start = std::chrono::steady_clock::now();
        refresh(); require_database();
        const auto before = internal::serialize_database(database);
        try {
            auto result = action();
            validate_constraints(database); internal::rebuild_indexes(database);
            if (!transaction) { result.message += commit(); committed(); }
            result.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            return result;
        } catch (...) {
            database = internal::deserialize_database(before, database.directory);
            throw;
        }
    }
};

Session::Session(Engine& engine) : impl_(std::make_unique<Impl>(engine)) {}
Session::~Session() = default;
QueryResult Session::execute(const std::string& sql) {
    const auto start = std::chrono::steady_clock::now();
    auto result = impl_->execute(sql);
    result.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return result;
}
std::vector<QueryResult> Session::execute_script(const std::string& script, bool stop_on_error) {
    std::vector<QueryResult> results;
    for (const auto& statement : split_sql_statements(script)) {
        try { results.push_back(execute(statement)); }
        catch (...) { if (stop_on_error) throw; }
    }
    return results;
}
std::string Session::current_database() const {
    std::lock_guard<std::recursive_mutex> lock(impl_->engine.impl_->mutex);
    return impl_->has_database ? impl_->database.name : "";
}
bool Session::in_transaction() const {
    std::lock_guard<std::recursive_mutex> lock(impl_->engine.impl_->mutex);
    return impl_->transaction;
}
std::vector<std::string> Session::tables() {
    std::lock_guard<std::recursive_mutex> lock(impl_->engine.impl_->mutex);
    impl_->refresh();
    impl_->require_database(); std::vector<std::string> names;
    for (const auto& [name, item] : impl_->database.tables) { (void)name; names.push_back(item.name); } return names;
}
std::vector<Column> Session::describe(const std::string& table_name) {
    std::lock_guard<std::recursive_mutex> lock(impl_->engine.impl_->mutex);
    impl_->refresh(); impl_->require_database(); return table(impl_->database, table_name).columns;
}

void Session::clear_database() {
    std::lock_guard<std::recursive_mutex> lock(impl_->engine.impl_->mutex);
    if (impl_->transaction) throw DbError("Commit or rollback the transaction before disconnecting");
    if (impl_->has_database) --impl_->engine.impl_->users[internal::lower(impl_->database.name)];
    impl_->database = Database{}; impl_->has_database = false; impl_->revision = 0;
}

std::vector<IndexInfo> Session::indexes(const std::string& name) {
    std::lock_guard<std::recursive_mutex> lock(impl_->engine.impl_->mutex);
    impl_->refresh(); impl_->require_database();
    std::vector<IndexInfo> result;
    for (const auto& [key, index] : table(impl_->database, name).indexes) {
        (void)key; result.push_back({index.name, index.column, index.unique, index.constraint_owned});
    }
    return result;
}

TablePage Session::browse_table(const std::string& name, const TableQuery& query) {
    std::lock_guard<std::recursive_mutex> lock(impl_->engine.impl_->mutex);
    impl_->refresh(); impl_->require_database();
    if (query.limit == 0 || query.limit > 1000) throw DbError("Page size must be between 1 and 1000");
    const auto& current = table(impl_->database, name);
    auto column = [&](const std::string& field) {
        const int c = current.column_index(field);
        if (c < 0) throw DbError("Unknown column: " + field);
        return static_cast<std::size_t>(c);
    };
    std::vector<std::size_t> filter_columns;
    for (const auto& filter : query.filters) {
        const auto c = column(filter.column); filter_columns.push_back(c);
        if (filter.op < FilterOp::Equal || filter.op > FilterOp::IsNotNull) throw DbError("Unknown filter operation");
        if (filter.op != FilterOp::IsNull && filter.op != FilterOp::IsNotNull && !filter.value.is_null) {
            const auto type = current.columns[c].type;
            if (type != filter.value.type && !((type == DataType::Int || type == DataType::Double) &&
                (filter.value.type == DataType::Int || filter.value.type == DataType::Double))) throw DbError("Filter type mismatch");
        }
    }
    std::optional<std::size_t> sort;
    if (!query.order_column.empty()) sort = column(query.order_column);
    std::vector<const Row*> matching;
    for (const auto& row : current.rows) {
        bool matches = true;
        for (std::size_t f = 0; f < query.filters.size(); ++f) {
            const auto& filter = query.filters[f]; const auto& value = row.values[filter_columns[f]];
            bool ok;
            if (filter.op == FilterOp::IsNull) ok = value.is_null;
            else if (filter.op == FilterOp::IsNotNull) ok = !value.is_null;
            else {
                const auto cmp = compare(value, filter.value);
                ok = cmp && (filter.op == FilterOp::Equal ? *cmp == 0 : filter.op == FilterOp::NotEqual ? *cmp != 0 :
                    filter.op == FilterOp::Less ? *cmp < 0 : filter.op == FilterOp::LessEqual ? *cmp <= 0 :
                    filter.op == FilterOp::Greater ? *cmp > 0 : *cmp >= 0);
            }
            if (!ok) { matches = false; break; }
        }
        if (matches) matching.push_back(&row);
    }
    std::sort(matching.begin(), matching.end(), [&](const Row* l, const Row* r) {
        if (sort) {
            const auto& a = l->values[*sort]; const auto& b = r->values[*sort];
            if (a.is_null != b.is_null) return query.descending ? !a.is_null : a.is_null;
            const auto cmp = compare(a, b);
            if (cmp && *cmp != 0) return query.descending ? *cmp > 0 : *cmp < 0;
        }
        return l->rid < r->rid;
    });
    TablePage page; page.columns = current.columns; page.total_rows = matching.size();
    page.offset = matching.empty() ? 0 : std::min(query.offset, (matching.size() - 1) / query.limit * query.limit);
    const auto end = page.offset + std::min(query.limit, matching.size() - page.offset);
    for (auto i = page.offset; i < end; ++i) page.rows.push_back(*matching[i]);
    return page;
}

QueryResult Session::create_table(const std::string& name, const std::vector<Column>& columns) {
    return impl_->mutate([&] {
        internal::validate_identifier(name);
        if (columns.empty()) throw DbError("A table must contain at least one column");
        Statement stmt; stmt.type = StmtType::CreateTable; stmt.table = name; stmt.columns = columns;
        for (auto& column : stmt.columns) {
            internal::validate_identifier(column.name);
            if (column.type < DataType::Int || column.type > DataType::Boolean) throw DbError("Invalid column type");
            if (column.type == DataType::VarChar && (column.varchar_length == 0 || column.varchar_length > 2147483647)) throw DbError("Invalid VARCHAR length");
            if (column.primary_key) column.not_null = column.unique = true;
            if (!column.references_table.empty()) { internal::validate_identifier(column.references_table); internal::validate_identifier(column.references_column); }
        }
        return impl_->dispatch(stmt);
    });
}

namespace {
std::vector<Value> checked_values(const Table& current, const std::vector<Value>& values) {
    if (values.size() != current.columns.size()) throw DbError("Column/value count mismatch");
    std::vector<Value> result;
    for (std::size_t c = 0; c < values.size(); ++c) result.push_back(coerce(values[c], current.columns[c]));
    return result;
}
std::size_t checked_row(const Table& current, const Row& expected) {
    const auto it = current.rid_positions.find(expected.rid);
    if (it == current.rid_positions.end()) throw DbError("Record changed or deleted; refresh before editing");
    const auto& values = current.rows[it->second].values;
    if (values.size() != expected.values.size()) throw DbError("Record schema changed; refresh before editing");
    for (std::size_t c = 0; c < values.size(); ++c)
        if (values[c].type != expected.values[c].type || values[c].key() != expected.values[c].key())
            throw DbError("Record changed or deleted; refresh before editing");
    return it->second;
}
}
QueryResult Session::insert_row(const std::string& name, const std::vector<Value>& values) {
    return impl_->mutate([&] {
        auto& current = table(impl_->database, name);
        TableHeap(current).insert(checked_values(current, values));
        QueryResult result; result.affected_rows = 1; result.message = "1 row(s) inserted"; return result;
    });
}
QueryResult Session::update_row(const std::string& name, const Row& expected, const std::vector<Value>& values) {
    return impl_->mutate([&] {
        auto& current = table(impl_->database, name);
        const auto position = checked_row(current, expected);
        current.rows[position].values = checked_values(current, values);
        QueryResult result; result.affected_rows = 1; result.message = "1 row(s) updated"; return result;
    });
}
QueryResult Session::delete_rows(const std::string& name, const std::vector<Row>& expected) {
    return impl_->mutate([&] {
        auto& current = table(impl_->database, name); std::set<std::int64_t> rids;
        for (const auto& row : expected) { checked_row(current, row); if (!rids.insert(row.rid).second) throw DbError("Duplicate selected row"); }
        current.rows.erase(std::remove_if(current.rows.begin(), current.rows.end(), [&](const Row& row) { return rids.count(row.rid) != 0; }), current.rows.end());
        QueryResult result; result.affected_rows = rids.size(); result.message = std::to_string(rids.size()) + " row(s) deleted"; return result;
    });
}

} // namespace minidb
