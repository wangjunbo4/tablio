#include "io.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

// ============================================================
// Test struct: simple aggregate, scalar fields
// ============================================================
struct Quote {
    int         code;
    int         time;
    int         price;
    int         volume;
    long long   cumVolume;
    double      amount;
    std::string symbol;
};

// ============================================================
// Test struct: with array fields (vector + std::array)
// ============================================================
struct Trade {
    int                     id;
    std::vector<int>        prices;
    std::vector<double>     amounts;
    std::vector<long long>  timestamps;
    std::array<float, 3>    factors;
    std::vector<std::string> tags;
};

// ============================================================
// Test struct: mixed expanded + collapsed arrays
// ============================================================
struct Tick {
    int                  id;
    std::array<float, 5> askPrices;   // will be expanded
    std::array<float, 5> bidPrices;   // stays collapsed (default)
};

// field_handler specialization: expand askPrices (field index 1)
template <>
struct io::field_handler<Tick, 1> : io::expanded_array_handler<Tick, 1> {};

// ============================================================
// Test struct: custom handler (only first 3 elements)
// ============================================================
struct CustomTick {
    int                  id;
    std::array<float, 5> prices;
};

// Custom handler: expose all 5 elements with custom names price_1..price_5
template <>
struct io::field_handler<CustomTick, 1> {
    using field_type = std::array<float, 5>;
    static constexpr std::size_t column_count = 5;

    static std::string column_name(std::size_t i) {
        return std::format("price_{}", i + 1);
    }
    static std::string to_string(const CustomTick& obj, std::size_t i) {
        return io::field_to_string(boost::pfr::get<1>(obj)[i]);
    }
    static void from_string(CustomTick& obj, std::string_view sv, std::size_t i) {
        io::string_to_field(sv, boost::pfr::get<1>(obj)[i]);
    }
};

// ============================================================
// Test helpers
// ============================================================
static int  passed = 0;
static int  failed = 0;

template <typename T>
void verify(const char* name, const std::vector<T>& orig, const std::vector<T>& roundtrip) {
    if (orig.size() != roundtrip.size()) {
        ++failed;
        std::cerr << "FAIL [" << name << "] size mismatch: " << orig.size() << " vs " << roundtrip.size() << "\n";
        return;
    }
    for (size_t i = 0; i < orig.size(); ++i) {
        // Compare field by field via PFR
        bool ok = true;
        io::for_each_field(orig[i], [&](const auto& val, auto idx) {
            const auto& rt_val = boost::pfr::get<decltype(idx)::value>(roundtrip[i]);
            if (val != rt_val) {
                ok = false;
            }
        });
        if (!ok) {
            ++failed;
            std::cerr << "FAIL [" << name << "] row " << i << " mismatch\n";
            return;
        }
    }
    ++passed;
    std::cout << "PASS [" << name << "] " << orig.size() << " rows roundtrip OK\n";
}

// ============================================================
// Main
// ============================================================
int main() {
    namespace fs = std::filesystem;
    fs::path test_dir = fs::temp_directory_path() / "tablio_test_data";
    fs::create_directories(test_dir);

    // Prepare test data
    std::vector<Quote> data;
    for (int i = 0; i < 100; ++i) {
        data.push_back(Quote{
            .code      = 100000 + i,
            .time      = 93000000 + i * 1000,
            .price     = 1000 + i,
            .volume    = 100 * i,
            .cumVolume = 1000000LL + i * 1000,
            .amount    = 12345.67 + i * 100.0,
            .symbol    = "TEST" + std::to_string(i),
        });
    }

    // CSV roundtrip
    {
        auto csv_path = test_dir / "test.csv";
        io::CsvWriter<Quote>::write(csv_path, data);
        auto loaded = io::CsvReader<Quote>::read(csv_path);
        verify("CSV", data, loaded);
        fs::remove(csv_path);
    }

    // Parquet roundtrip
    {
        auto pq_path = test_dir / "test.parquet";
        io::ParquetWriter<Quote>::write(pq_path, data);
        auto loaded = io::ParquetReader<Quote>::read(pq_path);
        verify("Parquet", data, loaded);
        fs::remove(pq_path);
    }

    // Array roundtrip (vector + std::array)
    {
        std::vector<Trade> trades;
        for (int i = 0; i < 50; ++i) {
            Trade t;
            t.id         = 1000 + i;
            t.prices     = {100 + i, 200 + i, 300 + i};
            t.amounts    = {1.5 + i, 2.5 + i, 3.5 + i, 4.5 + i};
            t.timestamps = {90000000LL + i, 90000001LL + i};
            t.factors    = {0.1f * i, 0.2f * i, 0.3f * i};
            t.tags       = {"tag_a_" + std::to_string(i), "tag_b_" + std::to_string(i)};
            trades.push_back(std::move(t));
        }

        // CSV array roundtrip
        {
            auto csv_path = test_dir / "test_array.csv";
            io::CsvWriter<Trade>::write(csv_path, trades);
            auto loaded = io::CsvReader<Trade>::read(csv_path);
            verify("CSV-array", trades, loaded);
            fs::remove(csv_path);
        }

        // Parquet array roundtrip
        {
            auto pq_path = test_dir / "test_array.parquet";
            io::ParquetWriter<Trade>::write(pq_path, trades);
            auto loaded = io::ParquetReader<Trade>::read(pq_path);
            verify("Parquet-array", trades, loaded);
            fs::remove(pq_path);
        }
    }

    // ============================================================
    // Test: mixed expanded + collapsed arrays
    // ============================================================
    {
        // Expand askPrices to 5 columns: askPrices1..askPrices5
        // bidPrices stays collapsed (pipe-delimited)
        std::vector<Tick> ticks;
        for (int i = 0; i < 30; ++i) {
            Tick t;
            t.id = 8000 + i;
            for (int j = 0; j < 5; ++j) {
                t.askPrices[j] = 10.5f * (i + 1) + static_cast<float>(j) * 0.1f;
                t.bidPrices[j] = 10.0f * (i + 1) - static_cast<float>(j) * 0.1f;
            }
            ticks.push_back(std::move(t));
        }

        auto csv_path = test_dir / "test_expanded.csv";
        io::CsvWriter<Tick>::write(csv_path, ticks);
        auto loaded = io::CsvReader<Tick>::read(csv_path);
        verify("CSV-expanded", ticks, loaded);
        fs::remove(csv_path);
    }

    // ============================================================
    // Test: custom handler (named price_1..price_5, demonstrates custom column naming)
    // ============================================================
    {
        std::vector<CustomTick> items;
        for (int i = 0; i < 20; ++i) {
            CustomTick t;
            t.id = 9000 + i;
            for (int j = 0; j < 5; ++j) {
                t.prices[j] = 100.0f * (i + 1) + static_cast<float>(j) * 1.5f;
            }
            items.push_back(std::move(t));
        }

        auto csv_path = test_dir / "test_custom.csv";
        io::CsvWriter<CustomTick>::write(csv_path, items);
        auto loaded = io::CsvReader<CustomTick>::read(csv_path);
        verify("CSV-custom-handler", items, loaded);
        fs::remove(csv_path);
    }

    fs::remove(test_dir);

    std::cout << "\n=== Results: " << passed << " passed, " << failed << " failed ===\n";
    return failed > 0 ? 1 : 0;
}
