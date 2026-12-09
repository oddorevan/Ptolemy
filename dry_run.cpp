#include "scratch.hpp"
#include "wallpaper.hpp"

#include <psapi.h>

#include <array>
#include <iomanip>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace roman;

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) {
        std::cerr << "Usage: PtolemyDryRun.exe <source.jpg>\n";
        return 2;
    }
    try {
        const fs::path source(argv[1]);
        const auto input = read_size(source);
        std::cout << "Source: " << input.width << 'x' << input.height << ", "
                  << fs::file_size(source) << " bytes\n";
        const std::array native_rects{Rect{-1920, -180, 0, 900}, Rect{0, 0, 2560, 1440}};
        const auto layout = Layout::from(native_rects);
        std::cout << "Simulated virtual layout: 1920x1080 at (-1920,-180), 2560x1440 at (0,0); "
                  << (layout.right_corner ? "bottom-right" : "bottom-left") << " anchor\n";
        Scratch temp;
        const std::array paths{temp.file(L"left.jpg"), temp.file(L"right.jpg")};
        Pipeline pipeline;
        std::optional<Point> previous;
        for (int rotation = 1; rotation <= 2; ++rotation) {
            const auto start = std::chrono::steady_clock::now();
            const auto result = pipeline.stage(source, layout, paths);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (!result.origin) throw std::runtime_error("No acceptable new crop found for the dry-run layout.");
            if (result.origin == previous) throw std::runtime_error("The dry run repeated the previous crop.");
            const auto origin = *result.origin;
            const Point anchor{origin.x + layout.bottom_corner.x, origin.y + layout.bottom_corner.y};
            const auto rects = layout.place(anchor);
            std::cout << "Rotation " << rotation << ": " << std::fixed << std::setprecision(2)
                      << std::chrono::duration<double>(elapsed).count() << " s, indexing "
                      << result.indexing.count() << " ms, " << result.attempts
                      << " full-resolution attempt(s), origin (" << origin.x << ',' << origin.y << ")\n";
            std::uintmax_t total = 0;
            for (size_t i = 0; i < paths.size(); ++i) {
                const auto size = read_size(paths[i]);
                const auto r = rects[i];
                if (size.width != r.width() || size.height != r.height() || !result.gaps[i].acceptable())
                    throw std::runtime_error("Staged wallpaper dimensions or gap check did not match.");
                const auto bytes = fs::file_size(paths[i]);
                total += bytes;
                std::cout << "  " << size.width << 'x' << size.height << " from (" << r.left << ',' << r.top
                          << "): " << bytes << " bytes, " << result.gaps[i].blank << '/' << result.gaps[i].total
                          << " flat near-black tiles\n";
            }
            std::cout << "  Total staged bytes: " << total << '\n';
            pipeline.remember(origin);
            previous = origin;
        }
        PROCESS_MEMORY_COUNTERS memory{};
        if (!GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)))
            throw std::runtime_error("Cannot read the dry run's peak working set.");
        std::cout << "Peak process working set: " << memory.PeakWorkingSetSize << " bytes\n";
        temp.clean();
        std::cout << "Temporary outputs removed. No Windows wallpaper or settings changed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Dry run failed: " << e.what() << '\n';
        return 1;
    }
}

