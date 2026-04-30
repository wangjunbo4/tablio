#pragma once

#include "reflect.h"

#include <charconv>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace io {

// ============================================================
// Value <-> string conversion
// ============================================================
template <typename T>
std::string field_to_string(const T& val) {
    if constexpr (is_array_like<T>::value) {
        std::string result;
        for (std::size_t i = 0; i < std::size(val); ++i) {
            if (i > 0) result += '|';
            result += field_to_string(val[i]);
        }
        return result;
    } else if constexpr (std::is_same_v<T, std::string>) {
        return val;
    } else if constexpr (std::is_same_v<T, bool>) {
        return val ? "1" : "0";
    } else if constexpr (std::is_enum_v<T>) {
        return std::format("{}", static_cast<std::underlying_type_t<T>>(val));
    } else {
        return std::format("{}", val);
    }
}

template <typename T>
void string_to_field(std::string_view sv, T& val) {
    if constexpr (is_array_like<T>::value) {
        using elem_t = array_value_t<T>;
        if constexpr (is_std_array<T>::value || is_c_array<T>::value) {
            constexpr auto N = is_std_array<T>::value ? std::tuple_size<T>::value : std::extent<T>::value;
            std::size_t idx = 0;
            std::size_t start = 0;
            for (std::size_t i = 0; i <= sv.size(); ++i) {
                if (i == sv.size() || sv[i] == '|') {
                    if (idx < N) {
                        string_to_field(sv.substr(start, i - start), val[idx]);
                    }
                    start = i + 1;
                    ++idx;
                }
            }
        } else {
            val.clear();
            std::size_t start = 0;
            for (std::size_t i = 0; i <= sv.size(); ++i) {
                if (i == sv.size() || sv[i] == '|') {
                    elem_t elem{};
                    string_to_field(sv.substr(start, i - start), elem);
                    val.push_back(std::move(elem));
                    start = i + 1;
                }
            }
        }
    } else if constexpr (std::is_same_v<T, std::string>) {
        val = sv;
    } else if constexpr (std::is_same_v<T, bool>) {
        val = (sv == "1" || sv == "true");
    } else if constexpr (std::is_enum_v<T>) {
        std::underlying_type_t<T> tmp{};
        std::from_chars(sv.data(), sv.data() + sv.size(), tmp);
        val = static_cast<T>(tmp);
    } else {
        std::from_chars(sv.data(), sv.data() + sv.size(), val);
    }
}

// ============================================================
// CsvWriter
// ============================================================
template <typename T>
struct CsvWriter {
    static void write(const std::filesystem::path& path, const std::vector<T>& data) {
        std::ofstream ofs(path);
        if (!ofs) {
            throw std::runtime_error(std::format("Cannot open file: {}", path.string()));
        }

        // Write header
        write_header(ofs);

        // Write rows
        for (const auto& row : data) {
            write_row(ofs, row);
        }
    }

private:
    static void write_header(std::ofstream& ofs) {
        constexpr auto N = field_count_v<T>;
        std::string line;
        bool first = true;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            auto emit = [&](auto Ic) {
                constexpr auto I = decltype(Ic)::value;
                using handler = field_handler<T, I>;
                for (std::size_t j = 0; j < handler::column_count; ++j) {
                    if (!first) line += ',';
                    first = false;
                    line += handler::column_name(j);
                }
            };
            (emit(std::integral_constant<std::size_t, Is>{}), ...);
        }(std::make_index_sequence<N>{});
        ofs << line << '\n';
    }

    static void write_row(std::ofstream& ofs, const T& row) {
        constexpr auto N = field_count_v<T>;
        std::string line;
        bool first = true;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            auto emit = [&](auto Ic) {
                constexpr auto I = decltype(Ic)::value;
                using handler = field_handler<T, I>;
                for (std::size_t j = 0; j < handler::column_count; ++j) {
                    if (!first) line += ',';
                    first = false;
                    line += handler::to_string(row, j);
                }
            };
            (emit(std::integral_constant<std::size_t, Is>{}), ...);
        }(std::make_index_sequence<N>{});
        ofs << line << '\n';
    }
};

// ============================================================
// CsvReader
// ============================================================
template <typename T>
struct CsvReader {
    static std::vector<T> read(const std::filesystem::path& path) {
        std::ifstream ifs(path);
        if (!ifs) {
            throw std::runtime_error(std::format("Cannot open file: {}", path.string()));
        }

        // Read header
        std::string header_line;
        if (!std::getline(ifs, header_line)) {
            return {};
        }
        auto col_map = build_column_map(header_line);

        // Read data
        std::vector<T> result;
        std::string     data_line;
        while (std::getline(ifs, data_line)) {
            if (data_line.empty()) continue;
            result.push_back(parse_row(data_line, col_map));
        }
        return result;
    }

private:
    static std::vector<std::vector<int>> build_column_map(const std::string& header_line) {
        constexpr auto N = field_count_v<T>;
        constexpr auto counts = column_counts_array<T>;
        std::vector<std::vector<int>> col_map(N);
        for (std::size_t i = 0; i < N; ++i) {
            col_map[i].assign(counts[i], -1);
        }

        std::stringstream ss(header_line);
        std::string       token;
        int               col_idx = 0;

        while (std::getline(ss, token, ',')) {
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                auto match = [&](auto Ic) {
                    constexpr auto I = decltype(Ic)::value;
                    using handler = field_handler<T, I>;
                    for (std::size_t j = 0; j < handler::column_count; ++j) {
                        if (handler::column_name(j) == token) {
                            col_map[I][j] = col_idx;
                        }
                    }
                };
                (match(std::integral_constant<std::size_t, Is>{}), ...);
            }(std::make_index_sequence<N>{});
            ++col_idx;
        }
        return col_map;
    }

    static T parse_row(const std::string& line, const std::vector<std::vector<int>>& col_map) {
        T                 obj;
        std::stringstream ss(line);
        std::string       token;

        // Gather all tokens as owning strings
        std::vector<std::string> tokens;
        while (std::getline(ss, token, ',')) {
            tokens.push_back(token);
        }

        // Assign to fields via column map
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            auto assign = [&](auto Ic) {
                constexpr auto I = decltype(Ic)::value;
                using handler = field_handler<T, I>;
                for (std::size_t j = 0; j < handler::column_count; ++j) {
                    int src = col_map[I][j];
                    if (src >= 0 && static_cast<std::size_t>(src) < tokens.size()) {
                        handler::from_string(obj, std::string_view(tokens[src]), j);
                    }
                }
            };
            (assign(std::integral_constant<std::size_t, Is>{}), ...);
        }(std::make_index_sequence<field_count_v<T>>{});

        return obj;
    }
};

} // namespace io
