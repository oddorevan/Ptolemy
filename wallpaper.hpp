#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <random>
#include <span>
#include <vector>

namespace roman {

inline constexpr int tile_size = 64;
inline constexpr int max_monitors = 16;

struct Point {
    int x, y;
    bool operator==(const Point&) const = default;
};

struct Rect {
    int left, top, right, bottom;
    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool operator==(const Rect&) const = default;
};

struct Layout {
    std::vector<Rect> monitors;
    Point size;
    Point bottom_corner;
    bool right_corner;

    static Layout from(std::span<const Rect> native_rects);
    std::vector<Rect> place(Point source_anchor) const;
    bool operator==(const Layout&) const = default;
};

struct Gaps {
    int blank = 0, total = 0;
    bool acceptable() const { return total > 0 && blank * 100 <= total; }
};

class Coverage {
public:
    Coverage(int columns, int rows, std::span<const std::uint8_t> has_signal);
    int blank_basis_points(Rect source_rect) const;

private:
    int stride_;
    std::vector<int> sums_;
};

struct Staged {
    std::optional<Point> origin;
    std::vector<Gaps> gaps;
    int attempts = 0;
    std::chrono::milliseconds indexing{};
};

class Pipeline {
public:
    Staged stage(const std::filesystem::path& source, const Layout& layout,
                 std::span<const std::filesystem::path> outputs);
    void remember(Point origin);

private:
    struct Source {
        std::filesystem::path path;
        std::uintmax_t bytes;
        std::filesystem::file_time_type modified;
        bool operator==(const Source&) const = default;
    };

    std::optional<Source> source_;
    std::optional<Layout> layout_;
    Point source_size_{};
    std::optional<Coverage> coverage_;
    std::vector<Point> recent_;
    std::mt19937 rng_{std::random_device{}()};
};

}

