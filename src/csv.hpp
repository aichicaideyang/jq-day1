#pragma once

#include "jq/events.hpp"

#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace jq {

enum class Input { Orders, Trades };

class Reader {
public:
    Reader(const std::filesystem::path& path, Input input);
    // Empty indicates EOF. Invalid rows and I/O failures throw.
    std::optional<Event> next();

private:
    std::filesystem::path path_;
    std::ifstream file_;
    Input input_;
    std::size_t line_number_ = 0;
    std::size_t width_ = 0;
    std::string line_;
    std::vector<std::string_view> fields_;
    std::array<std::size_t, 7> columns_{};
    std::optional<std::size_t> channel_col_;

    bool read_line();
    void split_line();
    void read_header();
    Event parse() const;
};

} // namespace jq
