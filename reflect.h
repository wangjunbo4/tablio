#pragma once

#include <boost/pfr/core.hpp>
#include <boost/pfr/core_name.hpp>
#include <boost/pfr/functions_for.hpp>
#include <boost/pfr/tuple_size.hpp>

#include <arrow/api.h>
#include <arrow/array/builder_binary.h>
#include <arrow/type.h>

#include <array>
#include <cstddef>
#include <format>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace io {

// ============================================================
// C++ type -> Arrow type mapping
// ============================================================
template <typename T>
struct arrow_traits {
    static_assert(sizeof(T) == 0, "Unsupported type for Arrow mapping");
};

template <>
struct arrow_traits<int> {
    using builder_type = arrow::Int32Builder;
    static std::shared_ptr<arrow::DataType> arrow_type() { return arrow::int32(); }
};

template <>
struct arrow_traits<long long> {
    using builder_type = arrow::Int64Builder;
    static std::shared_ptr<arrow::DataType> arrow_type() { return arrow::int64(); }
};

template <>
struct arrow_traits<float> {
    using builder_type = arrow::FloatBuilder;
    static std::shared_ptr<arrow::DataType> arrow_type() { return arrow::float32(); }
};

template <>
struct arrow_traits<double> {
    using builder_type = arrow::DoubleBuilder;
    static std::shared_ptr<arrow::DataType> arrow_type() { return arrow::float64(); }
};

template <>
struct arrow_traits<std::string> {
    using builder_type = arrow::StringBuilder;
    static std::shared_ptr<arrow::DataType> arrow_type() { return arrow::utf8(); }
};

template <>
struct arrow_traits<bool> {
    using builder_type = arrow::BooleanBuilder;
    static std::shared_ptr<arrow::DataType> arrow_type() { return arrow::boolean(); }
};

template <typename T>
    requires std::is_enum_v<T>
struct arrow_traits<T> {
    using builder_type = typename arrow_traits<std::underlying_type_t<T>>::builder_type;
    static std::shared_ptr<arrow::DataType> arrow_type() {
        return arrow_traits<std::underlying_type_t<T>>::arrow_type();
    }
};

// ============================================================
// Array type detection helpers
// ============================================================
template <typename T>
struct is_vector : std::false_type {};
template <typename T, typename A>
struct is_vector<std::vector<T, A>> : std::true_type {};

template <typename T>
struct is_std_array : std::false_type {};
template <typename T, std::size_t N>
struct is_std_array<std::array<T, N>> : std::true_type {};

template <typename T>
struct is_c_array : std::false_type {};
template <typename T, std::size_t N>
struct is_c_array<T[N]> : std::true_type {};

template <typename T>
struct is_array_like : std::bool_constant<is_vector<T>::value || is_std_array<T>::value || is_c_array<T>::value> {};

template <typename T>
struct array_value_type {};
template <typename T, typename A>
struct array_value_type<std::vector<T, A>> { using type = T; };
template <typename T, std::size_t N>
struct array_value_type<std::array<T, N>> { using type = T; };
template <typename T, std::size_t N>
struct array_value_type<T[N]> { using type = T; };
template <typename T>
using array_value_t = typename array_value_type<T>::type;

// ============================================================
// arrow_traits for array types
// ============================================================
template <typename T>
struct arrow_traits<std::vector<T>> {
    using builder_type = arrow::ListBuilder;
    static std::shared_ptr<arrow::DataType> arrow_type() {
        return arrow::list(arrow_traits<T>::arrow_type());
    }
};

template <typename T, std::size_t N>
struct arrow_traits<std::array<T, N>> {
    using builder_type = arrow::ListBuilder;
    static std::shared_ptr<arrow::DataType> arrow_type() {
        return arrow::list(arrow_traits<T>::arrow_type());
    }
};

template <typename T, std::size_t N>
struct arrow_traits<T[N]> {
    using builder_type = arrow::ListBuilder;
    static std::shared_ptr<arrow::DataType> arrow_type() {
        return arrow::list(arrow_traits<T>::arrow_type());
    }
};

template <typename T>
using arrow_builder_t = typename arrow_traits<T>::builder_type;

// ============================================================
// BuilderVariant for heterogeneous builder storage
// ============================================================
using BuilderVariant = std::variant<
    std::unique_ptr<arrow::Int32Builder>,
    std::unique_ptr<arrow::Int64Builder>,
    std::unique_ptr<arrow::FloatBuilder>,
    std::unique_ptr<arrow::DoubleBuilder>,
    std::unique_ptr<arrow::StringBuilder>,
    std::unique_ptr<arrow::BooleanBuilder>,
    std::unique_ptr<arrow::ListBuilder>>;

// ============================================================
// PFR helper aliases
// ============================================================
template <typename T>
inline constexpr std::size_t field_count_v = boost::pfr::tuple_size_v<T>;

template <std::size_t I, typename T>
constexpr std::string_view field_name() {
    return boost::pfr::get_name<I, T>();
}

template <std::size_t I, typename T>
using field_type_t = boost::pfr::tuple_element_t<I, T>;

// ============================================================
// Compile-time for-each over struct fields with index
// ============================================================
template <typename T, typename F, std::size_t... Is>
constexpr void for_each_field_impl(T&& obj, F&& f, std::index_sequence<Is...>) {
    (f(boost::pfr::get<Is>(obj), std::integral_constant<std::size_t, Is>{}), ...);
}

template <typename T, typename F>
constexpr void for_each_field(T&& obj, F&& f) {
    for_each_field_impl(
        std::forward<T>(obj),
        std::forward<F>(f),
        std::make_index_sequence<field_count_v<std::decay_t<T>>>{});
}

// ============================================================
// field_handler — per-field CSV column mapping customization
// ============================================================

// Forward declarations (defined in csv_io.h)
template <typename T>
std::string field_to_string(const T& val);
template <typename T>
void string_to_field(std::string_view sv, T& val);

// Default: collapsed mode (single column, pipe-delimited for arrays)
template <typename T, std::size_t I>
struct field_handler {
    using field_type = field_type_t<I, T>;
    static constexpr std::size_t column_count = 1;

    static std::string column_name(std::size_t /*sub_idx*/) {
        return std::string(field_name<I, T>());
    }
    static std::string to_string(const T& obj, std::size_t /*sub_idx*/) {
        return io::field_to_string(boost::pfr::get<I>(obj));
    }
    static void from_string(T& obj, std::string_view sv, std::size_t /*sub_idx*/) {
        io::string_to_field(sv, boost::pfr::get<I>(obj));
    }
};

// Built-in expanded mode: flatten std::array into N columns (fieldName1, fieldName2, ...)
template <typename T, std::size_t I>
struct expanded_array_handler {
    using field_type = field_type_t<I, T>;
    static_assert(is_std_array<field_type>::value, "expanded_array_handler requires std::array");
    static constexpr std::size_t N = boost::pfr::tuple_size_v<field_type>;
    static constexpr std::size_t column_count = N;

    static std::string column_name(std::size_t i) {
        return std::format("{}{}", field_name<I, T>(), i + 1);
    }
    static std::string to_string(const T& obj, std::size_t i) {
        return io::field_to_string(boost::pfr::get<I>(obj)[i]);
    }
    static void from_string(T& obj, std::string_view sv, std::size_t i) {
        io::string_to_field(sv, boost::pfr::get<I>(obj)[i]);
    }
};

// Compile-time column-count helpers
template <typename T>
inline constexpr auto column_counts_array = []<std::size_t... Is>(std::index_sequence<Is...>) {
    return std::array<std::size_t, sizeof...(Is)>{field_handler<T, Is>::column_count...};
}(std::make_index_sequence<field_count_v<T>>{});

template <typename T>
inline constexpr auto column_offsets_array = []() {
    constexpr auto counts = column_counts_array<T>;
    std::array<std::size_t, field_count_v<T> + 1> offsets{};
    offsets[0] = 0;
    for (std::size_t i = 0; i < field_count_v<T>; ++i) {
        offsets[i + 1] = offsets[i] + counts[i];
    }
    return offsets;
}();

template <typename T>
inline constexpr std::size_t total_column_count_v = column_offsets_array<T>[field_count_v<T>];

} // namespace io
