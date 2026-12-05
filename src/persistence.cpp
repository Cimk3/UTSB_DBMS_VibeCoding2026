#include "internal.hpp"

#include <cstring>
#include <cmath>

namespace minidb::internal {
namespace {

class Writer {
public:
    std::vector<std::uint8_t> bytes;
    template<typename T> void pod(const T& value) {
        const auto* ptr = reinterpret_cast<const std::uint8_t*>(&value);
        bytes.insert(bytes.end(), ptr, ptr + sizeof(T));
    }
    void string(const std::string& value) {
        pod(static_cast<std::uint32_t>(value.size()));
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    void value(const Value& value) {
        pod(value.type); pod(static_cast<std::uint8_t>(value.is_null));
        pod(value.integer); pod(value.floating); string(value.text); pod(static_cast<std::uint8_t>(value.boolean));
    }
};

class Reader {
public:
    explicit Reader(const std::vector<std::uint8_t>& bytes) : bytes_(bytes) {}
    template<typename T> T pod() {
        if (pos_ + sizeof(T) > bytes_.size()) throw DbError("Corrupt database snapshot");
        T value; std::memcpy(&value, bytes_.data() + pos_, sizeof(T)); pos_ += sizeof(T); return value;
    }
    std::string string() {
        const auto size = pod<std::uint32_t>();
        if (pos_ + size > bytes_.size()) throw DbError("Corrupt database string");
        std::string value(reinterpret_cast<const char*>(bytes_.data() + pos_), size); pos_ += size; return value;
    }
    Value value() {
        Value value; value.type = pod<DataType>(); value.is_null = pod<std::uint8_t>() != 0;
        value.integer = pod<std::int64_t>(); value.floating = pod<double>(); value.text = string(); value.boolean = pod<std::uint8_t>() != 0;
        if (value.type != DataType::Int && value.type != DataType::Double && value.type != DataType::VarChar && value.type != DataType::Boolean)
            throw DbError("Unknown value type in database snapshot");
        if (!value.is_null && value.type == DataType::Double && !std::isfinite(value.floating))
            throw DbError("Non-finite value in database snapshot");
        if (value.type == DataType::Double && value.floating == 0) value.floating = 0;
        return value;
    }
    bool finished() const { return pos_ == bytes_.size(); }
private:
    const std::vector<std::uint8_t>& bytes_;
    std::size_t pos_{0};
};

} // namespace

std::vector<std::uint8_t> serialize_database(const Database& database) {
    Writer writer;
    const char magic[8] = {'M','I','N','I','D','B','0','2'};
    writer.bytes.insert(writer.bytes.end(), magic, magic + 8);
    writer.string(database.name);
    writer.pod(static_cast<std::uint32_t>(database.tables.size()));
    for (const auto& [table_key, table] : database.tables) {
        (void)table_key;
        writer.string(table.name);
        writer.pod(table.next_rid);
        writer.pod(static_cast<std::uint32_t>(table.columns.size()));
        for (const auto& column : table.columns) {
            writer.string(column.name); writer.pod(column.type); writer.pod(static_cast<std::uint32_t>(column.varchar_length));
            writer.pod(static_cast<std::uint8_t>(column.not_null)); writer.pod(static_cast<std::uint8_t>(column.primary_key));
            writer.pod(static_cast<std::uint8_t>(column.unique)); writer.string(column.references_table); writer.string(column.references_column);
        }
        writer.pod(static_cast<std::uint32_t>(table.rows.size()));
        for (const auto& row : table.rows) {
            writer.pod(row.rid); writer.pod(static_cast<std::uint32_t>(row.values.size()));
            for (const auto& value : row.values) writer.value(value);
        }
        writer.pod(static_cast<std::uint32_t>(table.indexes.size()));
        for (const auto& [key, index] : table.indexes) {
            (void)key;
            writer.string(index.name); writer.string(index.column);
            writer.pod(static_cast<std::uint8_t>(index.unique));
            writer.pod(static_cast<std::uint8_t>(index.constraint_owned));
        }
    }
    return writer.bytes;
}

Database deserialize_database(const std::vector<std::uint8_t>& data, const std::filesystem::path& directory) {
    Reader reader(data);
    const auto magic = reader.pod<std::uint64_t>();
    std::uint64_t expected = 0;
    const char magic_bytes[8] = {'M','I','N','I','D','B','0','1'};
    std::memcpy(&expected, magic_bytes, 8);
    std::uint64_t expected_two = 0;
    std::memcpy(&expected_two, "MINIDB02", 8);
    if (magic != expected && magic != expected_two) throw DbError("Invalid or unsupported database snapshot");
    const bool v2 = magic == expected_two;
    Database database;
    database.directory = directory;
    database.name = reader.string();
    validate_identifier(database.name);
    const auto table_count = reader.pod<std::uint32_t>();
    for (std::uint32_t t = 0; t < table_count; ++t) {
        Table table;
        table.name = reader.string();
        validate_identifier(table.name);
        table.next_rid = reader.pod<std::int64_t>();
        const auto column_count = reader.pod<std::uint32_t>();
        for (std::uint32_t c = 0; c < column_count; ++c) {
            Column column;
            column.name = reader.string(); column.type = reader.pod<DataType>();
            validate_identifier(column.name);
            if (column.type < DataType::Int || column.type > DataType::Boolean) throw DbError("Invalid column type in snapshot");
            column.varchar_length = reader.pod<std::uint32_t>();
            column.not_null = reader.pod<std::uint8_t>() != 0;
            column.primary_key = reader.pod<std::uint8_t>() != 0;
            column.unique = reader.pod<std::uint8_t>() != 0;
            column.references_table = reader.string(); column.references_column = reader.string();
            if (table.column_index(column.name) >= 0) throw DbError("Duplicate column in database snapshot");
            table.columns.push_back(std::move(column));
        }
        const auto row_count = reader.pod<std::uint32_t>();
        for (std::uint32_t r = 0; r < row_count; ++r) {
            Row row; row.rid = reader.pod<std::int64_t>();
            const auto value_count = reader.pod<std::uint32_t>();
            if (value_count != table.columns.size()) throw DbError("Row width mismatch in database snapshot");
            for (std::uint32_t c = 0; c < value_count; ++c) row.values.push_back(reader.value());
            table.rows.push_back(std::move(row));
        }
        const auto index_count = reader.pod<std::uint32_t>();
        for (std::uint32_t i = 0; i < index_count; ++i) {
            Index index; index.name = reader.string(); index.column = reader.string(); index.unique = reader.pod<std::uint8_t>() != 0;
            if (v2) index.constraint_owned = reader.pod<std::uint8_t>() != 0;
            if (table.column_index(index.column) < 0) throw DbError("Invalid index in database snapshot");
            if (!table.indexes.emplace(lower(index.name), std::move(index)).second) throw DbError("Duplicate index in snapshot");
        }
        if (!database.tables.emplace(lower(table.name), std::move(table)).second) throw DbError("Duplicate table in database snapshot");
    }
    if (!reader.finished()) throw DbError("Trailing bytes in database snapshot");
    rebuild_indexes(database);
    return database;
}

void rebuild_indexes(Database& database) {
    for (auto& [table_name, table] : database.tables) {
        (void)table_name;
        table.rid_positions.clear();
        for (std::size_t r = 0; r < table.rows.size(); ++r)
            if (!table.rid_positions.emplace(table.rows[r].rid, r).second) throw DbError("Duplicate row identifier");
        for (const auto& column : table.columns) {
            if (column.primary_key) {
                const std::string index_name = "pk_" + lower(table.name);
                if (!table.indexes.count(lower(index_name))) table.indexes.emplace(lower(index_name), Index{index_name, column.name, true, BPlusTree{}, true});
            }
            if (column.unique && !column.primary_key) {
                const std::string index_name = "uq_" + lower(table.name) + "_" + lower(column.name);
                if (!table.indexes.count(lower(index_name))) table.indexes.emplace(lower(index_name), Index{index_name, column.name, true, BPlusTree{}, true});
            }
        }
        for (auto& [index_name, index] : table.indexes) {
            (void)index_name;
            index.tree.clear();
            const int column = table.column_index(index.column);
            if (column < 0) throw DbError("Index refers to a missing column: " + index.name);
            for (const auto& row : table.rows) {
                const auto& value = row.values.at(static_cast<std::size_t>(column));
                if (!value.is_null) index.tree.insert(value.key(), row.rid);
            }
        }
    }
}

} // namespace minidb::internal
