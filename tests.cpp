#include "scratch.hpp"
#include "wallpaper.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>

namespace {
namespace fs = std::filesystem;
using namespace roman;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Action>
void expect_error(Action action, std::string_view reason) {
    try {
        action();
    } catch (const std::exception& e) {
        require(std::string_view(e.what()).find(reason) != std::string_view::npos, e.what());
        return;
    }
    throw std::runtime_error("Expected an error.");
}

template<class Tone>
void fixture(const fs::path& path, int width, int height, Tone tone) {
    char error[jpeg_message_size]{};
    std::unique_ptr<jpeg_writer, decltype(&close_jpeg_writer)>
        writer(create_jpeg(path.c_str(), width, height, error), close_jpeg_writer);
    require(writer != nullptr, error);
    std::vector<std::uint8_t> row(static_cast<size_t>(width) * 3);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const auto value = static_cast<std::uint8_t>(tone(x, y));
            row[3 * x] = row[3 * x + 1] = row[3 * x + 2] = value;
        }
        require(write_jpeg_row(writer.get(), row.data(), error), error);
    }
    require(finish_jpeg(writer.get(), error), error);
}

int sample(const fs::path& path, int x, int y) {
    char error[jpeg_message_size]{};
    jpeg_size size{};
    std::unique_ptr<jpeg_reader, decltype(&close_jpeg)>
        reader(open_jpeg(path.c_str(), false, &size, error), close_jpeg);
    require(reader != nullptr, error);
    std::vector<std::uint8_t> row(static_cast<size_t>(size.width) * size.components);
    if (y) require(skip_jpeg(reader.get(), y, error), error);
    require(read_jpeg_row(reader.get(), row.data(), error), error);
    return row[x * size.components];
}

void native_geometry() {
    const std::array screens{Rect{-1920, -180, 0, 900}, Rect{0, 0, 2560, 1440}};
    const auto layout = Layout::from(screens);
    require(layout.size == Point{4480, 1620}, "The bounds lost signed offsets.");
    require(layout.right_corner && layout.bottom_corner == Point{4480, 1620},
            "The lowest right display should anchor the crop.");
    const auto placed = layout.place({5000, 2500});
    require(placed == std::vector<Rect>{{520, 880, 2440, 1960}, {2440, 1060, 5000, 2500}},
            "The native rectangles did not share a 1:1 transform.");

    const std::array tied{Rect{-1920, 360, 0, 1440}, Rect{0, 0, 2560, 1440}};
    require(Layout::from(tied).bottom_corner == Point{0, 1440}, "A bottom-edge tie must use the left corner.");
    const std::array overlapping{Rect{0, 0, 80, 60}, Rect{79, 20, 100, 70}};
    expect_error([&] { Layout::from(overlapping); }, "Overlapping");
}

void monitor_gaps() {
    Scratch scratch;
    const auto source = scratch.file(L"dim-field.jpg");
    const auto gap_source = scratch.file(L"sensor-gap.jpg");
    const std::array outputs{scratch.file(L"upper.jpg"), scratch.file(L"lower.jpg")};
    const std::array rejected{scratch.file(L"rejected-upper.jpg"), scratch.file(L"rejected-lower.jpg")};
    const std::array screens{Rect{-128, 0, 0, 64}, Rect{0, 64, 128, 192}};
    const auto layout = Layout::from(screens);
    const auto field = [](int x, int y) {
        const bool on_screen = (x < 128 && y < 64) || (x >= 128 && y >= 64);
        const bool star = x % 64 >= 24 && x % 64 < 32 && y % 64 >= 24 && y % 64 < 32;
        return on_screen ? (star ? 22 : 1) : 0;
    };
    fixture(source, 256, 192, field);
    Pipeline pipeline;
    const auto valid = pipeline.stage(source, layout, outputs);
    require(valid.origin == Point{0, 0}, "Dark star fields or gaps outside displays rejected a valid crop.");
    require(read_size(outputs[0]).width == 128 && read_size(outputs[0]).height == 64 &&
            read_size(outputs[1]).width == 128 && read_size(outputs[1]).height == 128,
            "The renderer wrote more than the visible monitor rectangles.");
    pipeline.remember(*valid.origin);
    const auto no_alternative = pipeline.stage(source, layout, outputs);
    require(!no_alternative.origin && no_alternative.attempts == 0,
            "An exact-fit source should keep the previous crop instead of rendering it again.");
    fixture(gap_source, 256, 192, [&](int x, int y) { return x >= 128 ? 0 : field(x, y); });
    const auto gap = pipeline.stage(gap_source, layout, rejected);
    require(!gap.origin && gap.gaps[0].acceptable() && !gap.gaps[1].acceptable(),
            "An empty monitor was accepted just because another monitor had signal.");
    require(!fs::exists(rejected[0]) && !fs::exists(rejected[1]), "Rejected crops left staged output files.");
    require(fs::exists(outputs[0]) && fs::exists(outputs[1]), "Rejected crop removed the previous set.");
}

void rotation_and_invalid_input() {
    Scratch scratch;
    const auto source = scratch.file(L"rotating-field.jpg");
    const std::array outputs{scratch.file(L"screen.jpg")};
    fixture(source, 289, 213, [](int x, int y) { return 20 + (x / 16) * 7 + (y / 16) * 4; });
    Pipeline pipeline;
    const auto layout = Layout::from(std::array{Rect{0, 0, 128, 128}});
    const auto first = pipeline.stage(source, layout, outputs);
    require(first.origin.has_value(), "No crop found in the valid fixture.");
    pipeline.remember(*first.origin);
    const auto second = pipeline.stage(source, layout, outputs);
    require(second.origin && second.origin != first.origin, "Rotation reused a crop despite other options.");
    for (const auto p : {Point{3, 6}, Point{31, 46}, Point{125, 122}}) {
        const int expected = sample(source, second.origin->x + p.x, second.origin->y + p.y);
        require(std::abs(sample(outputs[0], p.x, p.y) - expected) <= 4,
                "Output pixel coordinates do not match the selected source crop.");
    }

    expect_error([&] { pipeline.stage(source, Layout::from(std::array{Rect{0, 0, 290, 128}}), outputs); },
                 "smaller");
    expect_error([&] { pipeline.stage(source, layout, std::array{source}); }, "overwrite the source");
    fs::resize_file(source, fs::file_size(source) - 2);
    expect_error([&] { pipeline.stage(source, layout, outputs); }, "Premature end");
}

void search_around_a_gap() {
    Scratch scratch;
    const auto source = scratch.file(L"half-field.jpg");
    const std::array outputs{scratch.file(L"selected.jpg")};
    fixture(source, 512, 128, [](int x, int) { return x < 256 ? 0 : 28; });
    Pipeline pipeline;
    const auto layout = Layout::from(std::array{Rect{0, 0, 128, 128}});
    const auto result = pipeline.stage(source, layout, outputs);
    require(result.origin && result.origin->x >= 256 && sample(outputs.front(), 0, 64) > 7,
            "The coverage search selected a crop in the sensor gap despite a clean region.");
}

}

int main() {
    try {
        native_geometry();
        monitor_gaps();
        rotation_and_invalid_input();
        search_around_a_gap();
        std::cout << "Native-pixel geometry, coverage, rotation and source error tests passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

