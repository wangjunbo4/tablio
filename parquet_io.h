#pragma once

#include "reflect.h"

#include <arrow/api.h>
#include <arrow/array/builder_binary.h>
#include <arrow/io/file.h>
#include <arrow/io/memory.h>
#include <arrow/ipc/reader.h>
#include <arrow/table.h>
#include <parquet/arrow/reader.h>
#include <parquet/arrow/writer.h>
#include <parquet/properties.h>

#include <array>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace io {

// ============================================================
// Parquet writer options
// ============================================================
struct ParquetOptions {
    parquet::Compression::type compression      = parquet::Compression::ZSTD;
    int                        compression_level = 6;
    int64_t                    row_group_size    = 1024 * 1024;  // 1M rows per row group
};

// ============================================================
// ParquetWriter
// ============================================================
template <typename T>
struct ParquetWriter {
    static constexpr auto N = field_count_v<T>;
    using BuilderArray = std::array<BuilderVariant, N>;

    static void write(const std::filesystem::path& path, const std::vector<T>& data) {
        write(path, data, ParquetOptions{});
    }

    static void write(const std::filesystem::path& path, const std::vector<T>& data, const ParquetOptions& opts) {
        auto out                       = open_file(path);
        auto [schema, builders]        = make_schema_and_builders();
        append_data(data, builders);
        auto table                     = finish_table(schema, builders);
        write_table(table, out, opts);
    }

private:
    static std::shared_ptr<arrow::io::FileOutputStream> open_file(const std::filesystem::path& path) {
        auto res = arrow::io::FileOutputStream::Open(path.string());
        if (!res.ok()) {
            throw std::runtime_error(std::format("Cannot open parquet file: {} - {}", path.string(), res.status().ToString()));
        }
        return *res;
    }

    static auto make_schema_and_builders() {
        return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            std::vector<std::shared_ptr<arrow::Field>> fields;
            BuilderArray builders;

            auto make_field = [&](auto idx_c) {
                constexpr auto I = decltype(idx_c)::value;
                using FieldType  = field_type_t<I, T>;
                auto name        = field_name<I, T>();
                auto arrow_type  = arrow_traits<FieldType>::arrow_type();
                fields.push_back(arrow::field(std::string(name), arrow_type));
                if constexpr (is_array_like<FieldType>::value) {
                    using ElemType = array_value_t<FieldType>;
                    auto value_builder = std::make_shared<typename arrow_traits<ElemType>::builder_type>(
                        arrow::default_memory_pool());
                    builders[I] = std::make_unique<arrow::ListBuilder>(
                        arrow::default_memory_pool(), value_builder, arrow_type);
                } else {
                    builders[I] = std::make_unique<typename arrow_traits<FieldType>::builder_type>(
                        arrow::default_memory_pool());
                }
            };
            (make_field(std::integral_constant<std::size_t, Is>{}), ...);

            return std::make_pair(arrow::schema(fields), std::move(builders));
        }(std::make_index_sequence<N>{});
    }

    static void append_data(const std::vector<T>& data, BuilderArray& builders) {
        for (const auto& row : data) {
            for_each_field(row, [&](const auto& val, auto idx) {
                constexpr auto I = decltype(idx)::value;
                using FieldType  = std::decay_t<decltype(val)>;
                auto& builder    = std::get<std::unique_ptr<typename arrow_traits<FieldType>::builder_type>>(builders[I]);

                if constexpr (is_array_like<FieldType>::value) {
                    auto  status = builder->Append();
                    if (!status.ok()) {
                        throw std::runtime_error(std::format("Failed to start list field {}: {}", I, status.ToString()));
                    }
                    using ElemType = array_value_t<FieldType>;
                    auto* val_builder = static_cast<typename arrow_traits<ElemType>::builder_type*>(
                        static_cast<arrow::ListBuilder*>(builder.get())->value_builder());
                    for (const auto& elem : val) {
                        if constexpr (std::is_enum_v<ElemType>) {
                            status = val_builder->Append(static_cast<std::underlying_type_t<ElemType>>(elem));
                        } else {
                            status = val_builder->Append(elem);
                        }
                        if (!status.ok()) {
                            throw std::runtime_error(std::format("Failed to append list element field {}: {}", I, status.ToString()));
                        }
                    }
                } else if constexpr (std::is_enum_v<FieldType>) {
                    auto status = builder->Append(static_cast<std::underlying_type_t<FieldType>>(val));
                    if (!status.ok()) {
                        throw std::runtime_error(std::format("Failed to append field {}: {}", I, status.ToString()));
                    }
                } else {
                    auto status = builder->Append(val);
                    if (!status.ok()) {
                        throw std::runtime_error(std::format("Failed to append field {}: {}", I, status.ToString()));
                    }
                }
            });
        }
    }

    static std::shared_ptr<arrow::Table> finish_table(
        const std::shared_ptr<arrow::Schema>& schema,
        BuilderArray&                         builders) {

        std::vector<std::shared_ptr<arrow::Array>> arrays(N);

        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            auto finish = [&](auto idx_c) {
                constexpr auto I = decltype(idx_c)::value;
                auto status = std::visit([&](auto& b) { return b->Finish(&arrays[I]); }, builders[I]);
                if (!status.ok()) {
                    throw std::runtime_error(std::format("Failed to finish builder {}: {}", I, status.ToString()));
                }
            };
            (finish(std::integral_constant<std::size_t, Is>{}), ...);
        }(std::make_index_sequence<N>{});

        return arrow::Table::Make(schema, arrays);
    }

    static void write_table(
        const std::shared_ptr<arrow::Table>&               table,
        const std::shared_ptr<arrow::io::FileOutputStream>& out,
        const ParquetOptions&                              opts) {
        auto b = parquet::WriterProperties::Builder();
        b.compression(opts.compression);
        b.compression_level(opts.compression_level);
        auto props = b.build();
        auto status = parquet::arrow::WriteTable(*table, arrow::default_memory_pool(), out, opts.row_group_size, props);
        if (!status.ok()) {
            throw std::runtime_error(std::format("Failed to write parquet: {}", status.ToString()));
        }
    }
};

// ============================================================
// ParquetReader
// ============================================================
template <typename T>
struct ParquetReader {
    static std::vector<T> read(const std::filesystem::path& path) {
        auto table = read_table(path);
        return table_to_structs(table);
    }

private:
    static std::shared_ptr<arrow::Table> read_table(const std::filesystem::path& path) {
        auto file_result = arrow::io::ReadableFile::Open(path.string());
        if (!file_result.ok()) {
            throw std::runtime_error(std::format("Cannot open parquet file: {}", path.string()));
        }
        auto file = *file_result;

        auto reader_result = parquet::arrow::OpenFile(file, arrow::default_memory_pool());
        if (!reader_result.ok()) {
            throw std::runtime_error(std::format("Cannot open parquet reader: {}", reader_result.status().ToString()));
        }
        auto reader = std::move(*reader_result);

        std::shared_ptr<arrow::Table> table;
        auto status = reader->ReadTable(&table);
        if (!status.ok()) {
            throw std::runtime_error(std::format("Cannot read parquet table: {}", status.ToString()));
        }

        return table;
    }

    static std::vector<T> table_to_structs(const std::shared_ptr<arrow::Table>& table) {
        constexpr auto N     = field_count_v<T>;
        auto           nrows = table->num_rows();
        auto           schema     = table->schema();
        auto           file_field_count = schema->num_fields();

        std::vector<int> col_map(N, -1);
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            auto map_col = [&](auto idx_c) {
                constexpr auto I    = decltype(idx_c)::value;
                auto           name = field_name<I, T>();
                for (int j = 0; j < file_field_count; ++j) {
                    if (schema->field(j)->name() == name) {
                        col_map[I] = j;
                        break;
                    }
                }
            };
            (map_col(std::integral_constant<std::size_t, Is>{}), ...);
        }(std::make_index_sequence<N>{});

        std::vector<T> result(nrows);

        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            auto read_col = [&](auto idx_c) {
                constexpr auto I   = decltype(idx_c)::value;
                using FieldType    = field_type_t<I, T>;
                int            col = col_map[I];
                if (col < 0) return;

                auto chunked = table->column(col);
                for (int64_t row = 0; row < nrows; ++row) {
                    boost::pfr::get<I>(result[row]) = value_at<FieldType>(chunked, row);
                }
            };
            (read_col(std::integral_constant<std::size_t, Is>{}), ...);
        }(std::make_index_sequence<N>{});

        return result;
    }

    template <typename FieldType>
    static FieldType value_at(const std::shared_ptr<arrow::ChunkedArray>& chunked, int64_t row) {
        int     chunk_idx = 0;
        int64_t offset    = 0;
        for (int i = 0; i < chunked->num_chunks(); ++i) {
            int64_t len = chunked->chunk(i)->length();
            if (row < offset + len) {
                chunk_idx = i;
                break;
            }
            offset += len;
        }
        int64_t local_row = row - offset;
        auto    chunk     = chunked->chunk(chunk_idx);

        if constexpr (is_array_like<FieldType>::value) {
            return read_list<FieldType>(chunk, local_row);
        } else if constexpr (std::is_enum_v<FieldType>) {
            return static_cast<FieldType>(value_at<std::underlying_type_t<FieldType>>(chunked, row));
        } else if constexpr (std::is_same_v<FieldType, bool>) {
            return std::static_pointer_cast<arrow::BooleanArray>(chunk)->Value(local_row);
        } else if constexpr (std::is_same_v<FieldType, int>) {
            return std::static_pointer_cast<arrow::Int32Array>(chunk)->Value(local_row);
        } else if constexpr (std::is_same_v<FieldType, long long>) {
            return std::static_pointer_cast<arrow::Int64Array>(chunk)->Value(local_row);
        } else if constexpr (std::is_same_v<FieldType, float>) {
            return std::static_pointer_cast<arrow::FloatArray>(chunk)->Value(local_row);
        } else if constexpr (std::is_same_v<FieldType, double>) {
            return std::static_pointer_cast<arrow::DoubleArray>(chunk)->Value(local_row);
        } else if constexpr (std::is_same_v<FieldType, std::string>) {
            return std::static_pointer_cast<arrow::StringArray>(chunk)->GetString(local_row);
        } else {
            static_assert(sizeof(FieldType) == 0, "Unsupported field type in parquet reader");
            return {}; // unreachable
        }
    }

    template <typename FieldType>
    static FieldType read_list(const std::shared_ptr<arrow::Array>& chunk, int64_t local_row) {
        using ElemType = array_value_t<FieldType>;
        auto list_arr  = std::static_pointer_cast<arrow::ListArray>(chunk);
        auto values    = list_arr->values();
        auto val_offset = list_arr->value_offset(local_row);
        auto val_length = list_arr->value_length(local_row);

        if constexpr (is_std_array<FieldType>::value || is_c_array<FieldType>::value) {
            FieldType result{};
            constexpr auto n = is_std_array<FieldType>::value
                ? static_cast<int64_t>(std::tuple_size_v<FieldType>)
                : static_cast<int64_t>(std::extent_v<FieldType>);
            for (int64_t i = 0; i < val_length && i < n; ++i) {
                result[i] = scalar_at<ElemType>(values, val_offset + i);
            }
            return result;
        } else {
            FieldType result;
            result.reserve(static_cast<std::size_t>(val_length));
            for (int64_t i = 0; i < val_length; ++i) {
                result.push_back(scalar_at<ElemType>(values, val_offset + i));
            }
            return result;
        }
    }

    template <typename ElemType>
    static ElemType scalar_at(const std::shared_ptr<arrow::Array>& arr, int64_t idx) {
        if constexpr (std::is_enum_v<ElemType>) {
            return static_cast<ElemType>(scalar_at<std::underlying_type_t<ElemType>>(arr, idx));
        } else if constexpr (std::is_same_v<ElemType, bool>) {
            return std::static_pointer_cast<arrow::BooleanArray>(arr)->Value(idx);
        } else if constexpr (std::is_same_v<ElemType, int>) {
            return std::static_pointer_cast<arrow::Int32Array>(arr)->Value(idx);
        } else if constexpr (std::is_same_v<ElemType, long long>) {
            return std::static_pointer_cast<arrow::Int64Array>(arr)->Value(idx);
        } else if constexpr (std::is_same_v<ElemType, float>) {
            return std::static_pointer_cast<arrow::FloatArray>(arr)->Value(idx);
        } else if constexpr (std::is_same_v<ElemType, double>) {
            return std::static_pointer_cast<arrow::DoubleArray>(arr)->Value(idx);
        } else if constexpr (std::is_same_v<ElemType, std::string>) {
            return std::static_pointer_cast<arrow::StringArray>(arr)->GetString(idx);
        } else {
            static_assert(sizeof(ElemType) == 0, "Unsupported element type in list reader");
            return {}; // unreachable
        }
    }
};

} // namespace io
