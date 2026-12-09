#include "wallpaper.hpp"
#include "jpeg_stream.h"

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace roman {
namespace fs = std::filesystem;
namespace {

constexpr int max_jpeg_edge = 65500;
constexpr std::int64_t max_monitor_pixels = 64'000'000;
constexpr int preview_scale = 8;
constexpr int preview_threshold = 2;
constexpr int pixel_threshold = 7;
constexpr int max_attempts = 4;
constexpr int recent_limit = 8;

int tiles_for(int extent) { return (extent + tile_size - 1) / tile_size; }

Rect translate(Rect rect, Point by) {
    return {rect.left + by.x, rect.top + by.y, rect.right + by.x, rect.bottom + by.y};
}

bool overlap(Rect a, Rect b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

class Decoder {
public:
    explicit Decoder(const fs::path& path, bool preview = false) {
        handle_.reset(open_jpeg(path.c_str(), preview, &size, error_));
        check(handle_ != nullptr);
    }

    unsigned cropped_row(int left, int right, std::vector<std::uint8_t>& row) {
        auto x = static_cast<unsigned>(left);
        auto width = static_cast<unsigned>(right - left);
        check(crop_jpeg(handle_.get(), &x, &width, error_));
        row.resize(static_cast<size_t>(width) * size.components);
        return x;
    }

    void skip(unsigned count) { check(skip_jpeg(handle_.get(), count, error_)); }
    void read(std::span<std::uint8_t> row) { check(read_jpeg_row(handle_.get(), row.data(), error_)); }
    void finish() { check(finish_jpeg_read(handle_.get(), error_)); }

    jpeg_size size{};

private:
    void check(bool ok) const {
        if (!ok) throw std::runtime_error(error_);
    }

    std::unique_ptr<jpeg_reader, decltype(&close_jpeg)> handle_{nullptr, close_jpeg};
    char error_[jpeg_message_size]{};
};

bool has_signal(std::span<const std::uint8_t> rgb, int threshold) {
    return std::any_of(rgb.begin(), rgb.end(), [=](auto channel) { return channel > threshold; });
}

std::pair<Point, Coverage> index_source(const fs::path& path) {
    Decoder preview(path, true);
    const Point size{preview.size.source_width, preview.size.source_height};
    const int columns = tiles_for(size.x);
    const int rows = tiles_for(size.y);
    constexpr int preview_tile = tile_size / preview_scale;
    std::vector<std::uint8_t> signal(static_cast<size_t>(columns) * rows);
    std::vector<std::uint8_t> line(static_cast<size_t>(preview.size.width) * 3);
    for (int y = 0; y < preview.size.height; ++y) {
        preview.read(line);
        for (int x = 0; x < preview.size.width; x += preview_tile) {
            auto& tile = signal[static_cast<size_t>(y / preview_tile) * columns + x / preview_tile];
            if (tile) continue;
            const int pixels = std::min(preview_tile, preview.size.width - x);
            tile = has_signal(std::span{line}.subspan(static_cast<size_t>(x) * 3, pixels * 3),
                              preview_threshold);
        }
    }
    preview.finish();
    return {size, Coverage(columns, rows, signal)};
}

class MonitorOutput {
public:
    MonitorOutput(Rect rect, const fs::path& path)
        : rect(rect), columns_(tiles_for(rect.width())),
          signal_(static_cast<size_t>(columns_) * tiles_for(rect.height())) {
        writer_.reset(create_jpeg(path.c_str(), rect.width(), rect.height(), error_));
        check(writer_ != nullptr);
    }

    void write(int y, std::span<const std::uint8_t> rgb) {
        const size_t tile_row = static_cast<size_t>((y - rect.top) / tile_size) * columns_;
        for (int x = 0; x < rect.width(); x += tile_size) {
            auto& tile = signal_[tile_row + x / tile_size];
            if (tile) continue;
            const int pixels = std::min(tile_size, rect.width() - x);
            tile = has_signal(rgb.subspan(static_cast<size_t>(x) * 3, pixels * 3), pixel_threshold);
        }
        check(write_jpeg_row(writer_.get(), rgb.data(), error_));
    }

    Gaps gaps() const {
        return {static_cast<int>(std::count(signal_.begin(), signal_.end(), 0)),
                static_cast<int>(signal_.size())};
    }

    void finish() { check(finish_jpeg(writer_.get(), error_)); }

    Rect rect;

private:
    void check(bool ok) const {
        if (!ok) throw std::runtime_error(error_);
    }

    int columns_;
    std::vector<std::uint8_t> signal_;
    char error_[jpeg_message_size]{};
    std::unique_ptr<jpeg_writer, decltype(&close_jpeg_writer)> writer_{nullptr, close_jpeg_writer};
};

std::vector<Gaps> render(const fs::path& source, Point source_size, std::span<const Rect> rects,
                         std::span<const fs::path> paths) {
    Decoder decoder(source);
    if (decoder.size.width != source_size.x || decoder.size.height != source_size.y)
        throw std::runtime_error("The source JPEG changed during rotation.");
    int left = rects.front().left, right = rects.front().right;
    int bottom = 0;
    std::vector<MonitorOutput> outputs;
    outputs.reserve(rects.size());
    for (size_t i = 0; i < rects.size(); ++i) {
        const auto rect = rects[i];
        left = std::min(left, rect.left);
        right = std::max(right, rect.right);
        bottom = std::max(bottom, rect.bottom);
        outputs.emplace_back(rect, paths[i]);
    }
    std::vector<std::uint8_t> row;
    const int row_left = static_cast<int>(decoder.cropped_row(left, right, row));
    for (int y = 0; y < bottom;) {
        int next = bottom;
        bool visible = false;
        for (const auto& output : outputs) {
            visible |= y >= output.rect.top && y < output.rect.bottom;
            if (output.rect.top > y) next = std::min(next, output.rect.top);
        }
        if (!visible) {
            decoder.skip(next - y);
            y = next;
            continue;
        }
        decoder.read(row);
        for (auto& output : outputs) {
            const auto rect = output.rect;
            if (y >= rect.top && y < rect.bottom)
                output.write(y, std::span{row}.subspan(static_cast<size_t>(rect.left - row_left) * 3,
                                                       static_cast<size_t>(rect.width()) * 3));
        }
        ++y;
    }

    std::vector<Gaps> result;
    for (const auto& output : outputs) result.push_back(output.gaps());
    if (std::ranges::all_of(result, &Gaps::acceptable))
        for (auto& output : outputs) output.finish();
    return result;
}

struct Candidate {
    Point origin;
    int preview_penalty;
    bool recent;
};

std::vector<Candidate> candidates(const Layout& layout, const Coverage& coverage, Point limit,
                                  std::span<const Point> recent, std::mt19937& rng) {
    std::vector<Candidate> results;
    auto add = [&](Point origin) {
        if ((!recent.empty() && origin == recent.back()) ||
            std::ranges::any_of(results, [&](const Candidate& c) { return c.origin == origin; }))
            return;
        int penalty = 0;
        for (auto rect : layout.monitors)
            penalty = std::max(penalty, coverage.blank_basis_points(translate(rect, origin)));
        results.push_back({origin, penalty, std::ranges::find(recent, origin) != recent.end()});
    };

    std::uniform_int_distribution<int> x(0, limit.x), y(0, limit.y);
    for (int i = 0; i < 192; ++i) add({x(rng), y(rng)});
    for (int j = 0; j <= 8; ++j)
        for (int i = 0; i <= 8; ++i)
            add({limit.x * i / 8, limit.y * j / 8});

    std::ranges::stable_sort(results, [](const Candidate& a, const Candidate& b) {
        return std::pair{a.preview_penalty, a.recent} < std::pair{b.preview_penalty, b.recent};
    });
    return results;
}

}

Layout Layout::from(std::span<const Rect> native_rects) {
    if (native_rects.empty() || native_rects.size() > max_monitors)
        throw std::runtime_error("A layout needs between 1 and 16 active displays.");
    Rect bounds = native_rects.front();
    std::int64_t pixels = 0;
    for (size_t i = 0; i < native_rects.size(); ++i) {
        const auto r = native_rects[i];
        const auto w = static_cast<std::int64_t>(r.right) - r.left;
        const auto h = static_cast<std::int64_t>(r.bottom) - r.top;
        if (w <= 0 || h <= 0 || w > max_jpeg_edge || h > max_jpeg_edge)
            throw std::runtime_error("A display rectangle has unsupported dimensions.");
        pixels += w * h;
        for (size_t j = 0; j < i; ++j)
            if (overlap(r, native_rects[j]))
                throw std::runtime_error("Overlapping display rectangles are not supported.");
        bounds = {std::min(bounds.left, r.left), std::min(bounds.top, r.top),
                  std::max(bounds.right, r.right), std::max(bounds.bottom, r.bottom)};
    }
    const auto width = static_cast<std::int64_t>(bounds.right) - bounds.left;
    const auto height = static_cast<std::int64_t>(bounds.bottom) - bounds.top;
    if (width > max_jpeg_edge || height > max_jpeg_edge || pixels > max_monitor_pixels)
        throw std::runtime_error("This display layout exceeds the wallpaper render limit.");

    Layout result{{}, {static_cast<int>(width), static_cast<int>(height)}, {}, false};
    int low_left = result.size.x, low_right = 0;
    for (const auto r : native_rects) {
        const Rect local{r.left - bounds.left, r.top - bounds.top,
                         r.right - bounds.left, r.bottom - bounds.top};
        result.monitors.push_back(local);
        if (local.bottom == result.size.y) {
            low_left = std::min(low_left, local.left);
            low_right = std::max(low_right, local.right);
        }
    }
    result.right_corner = result.size.x - low_right < low_left;
    result.bottom_corner = {result.right_corner ? low_right : low_left, result.size.y};
    return result;
}

std::vector<Rect> Layout::place(Point source_anchor) const {
    const Point offset{source_anchor.x - bottom_corner.x, source_anchor.y - bottom_corner.y};
    std::vector<Rect> result;
    for (const auto rect : monitors) result.push_back(translate(rect, offset));
    return result;
}

Coverage::Coverage(int columns, int rows, std::span<const std::uint8_t> has_signal)
    : stride_(columns + 1), sums_(static_cast<size_t>(stride_) * (rows + 1)) {
    for (int y = 0; y < rows; ++y) {
        int row_sum = 0;
        for (int x = 0; x < columns; ++x) {
            row_sum += !has_signal[static_cast<size_t>(y) * columns + x];
            sums_[static_cast<size_t>(y + 1) * stride_ + x + 1] =
                row_sum + sums_[static_cast<size_t>(y) * stride_ + x + 1];
        }
    }
}

int Coverage::blank_basis_points(Rect r) const {
    auto sum = [this](int x, int y) { return sums_[static_cast<size_t>(y) * stride_ + x]; };
    // Include partial tiles at the crop edges so a dark band cannot disappear from the estimate.
    auto prefix_area = [&](int px, int py) {
        const int x = px / tile_size, y = py / tile_size;
        const int dx = px % tile_size, dy = py % tile_size;
        const int cells = sum(x, y);
        auto area = static_cast<std::int64_t>(cells) * tile_size * tile_size;
        if (dx) area += (sum(x + 1, y) - cells) * dx * tile_size;
        if (dy) area += (sum(x, y + 1) - cells) * tile_size * dy;
        if (dx && dy) area += (sum(x + 1, y + 1) - sum(x + 1, y) - sum(x, y + 1) + cells) * dx * dy;
        return area;
    };
    const auto covered = prefix_area(r.right, r.bottom) - prefix_area(r.left, r.bottom) -
                         prefix_area(r.right, r.top) + prefix_area(r.left, r.top);
    return static_cast<int>(covered * 10'000 / (static_cast<std::int64_t>(r.width()) * r.height()));
}

Staged Pipeline::stage(const fs::path& path, const Layout& layout, std::span<const fs::path> outputs) {
    if (outputs.size() != layout.monitors.size())
        throw std::runtime_error("A wallpaper output path is required for each display.");
    for (const auto& output : outputs) {
        if (fs::exists(output) && fs::equivalent(path, output))
            throw std::runtime_error("A wallpaper output cannot overwrite the source JPEG.");
    }
    auto stamp = [&] { return Source{path, fs::file_size(path), fs::last_write_time(path)}; };
    const auto current_source = stamp();
    Staged result;
    if (source_ != current_source) {
        const auto start = std::chrono::steady_clock::now();
        auto [size, coverage] = index_source(path);
        if (stamp() != current_source) throw std::runtime_error("The source JPEG changed while indexing.");
        source_size_ = size;
        coverage_ = std::move(coverage);
        source_ = current_source;
        recent_.clear();
        result.indexing =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    }
    const Point limit{source_size_.x - layout.size.x, source_size_.y - layout.size.y};
    if (limit.x < 0 || limit.y < 0)
        throw std::runtime_error("The source JPEG is smaller than the full native-pixel display layout.");
    if (layout_ != layout) {
        layout_ = layout;
        recent_.clear();
    }
    for (const auto& candidate : candidates(layout, *coverage_, limit, recent_, rng_)) {
        if (result.attempts >= max_attempts) break;
        ++result.attempts;
        const auto origin = candidate.origin;
        const Point anchor{origin.x + layout.bottom_corner.x, origin.y + layout.bottom_corner.y};
        result.gaps = render(path, source_size_, layout.place(anchor), outputs);
        if (stamp() != current_source) throw std::runtime_error("The source JPEG changed during rotation.");
        if (std::ranges::all_of(result.gaps, &Gaps::acceptable)) {
            result.origin = origin;
            return result;
        }
        for (const auto& output : outputs) fs::remove(output);
    }
    return result;
}

void Pipeline::remember(Point origin) {
    std::erase(recent_, origin);
    recent_.push_back(origin);
    if (recent_.size() > recent_limit) recent_.erase(recent_.begin());
}

}

