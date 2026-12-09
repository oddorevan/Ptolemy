#pragma once

#include "jpeg_stream.h"

#include <windows.h>
#include <objbase.h>

#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace roman {

class Scratch {
public:
    Scratch() {
        GUID id{};
        wchar_t name[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, static_cast<int>(std::size(name))))
            throw std::runtime_error("Could not name the temporary output directory.");
        folder_ = std::filesystem::temp_directory_path() / (std::wstring(L"Ptolemy-") + name);
        if (!std::filesystem::create_directory(folder_))
            throw std::runtime_error("Could not create a unique temporary output directory.");
    }

    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;

    std::filesystem::path file(const wchar_t* name) {
        return files_.emplace_back(folder_ / name);
    }

    void clean() {
        for (const auto& path : files_) std::filesystem::remove(path);
        if (!folder_.empty()) {
            std::filesystem::remove(folder_);
            folder_.clear();
        }
    }

    ~Scratch() {
        try {
            clean();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "Temporary output cleanup failed: %s\n", e.what());
        }
    }

private:
    std::filesystem::path folder_;
    std::vector<std::filesystem::path> files_;
};

inline jpeg_size read_size(const std::filesystem::path& path) {
    jpeg_size size{};
    char error[jpeg_message_size]{};
    auto reader = open_jpeg(path.c_str(), false, &size, error);
    if (!reader) throw std::runtime_error(error);
    close_jpeg(reader);
    return size;
}

}

