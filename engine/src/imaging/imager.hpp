#pragma once
#include "../fs/types.hpp"
#include "../io/device.hpp"
#include <string>
#include <vector>

namespace arsh {

struct ImageOptions {
    uint32_t block_size = 1u << 20;  // bytes per read; rounded to sector size
    uint32_t retries = 1;            // per-sector retries on read errors
    bool resume = true;              // continue from <image>.arshmap if present
    uint32_t checkpoint_mb = 64;     // flush + save state every N MiB
};

enum class ImageStatus { Completed = 0, Paused = 1, DeviceRemoved = 2, Failed = 3 };

struct BadRange { uint64_t offset; uint64_t length; };

struct ImageResult {
    ImageStatus status = ImageStatus::Failed;
    std::string error;
    uint64_t bytes_done = 0;
    uint64_t total = 0;
    uint64_t bad_bytes = 0;
    std::vector<BadRange> bad_ranges;
    std::string sha256;          // set when Completed
    std::string map_path;
    std::string log_path;
};

// Images `src` sector by sector to `image_path`. The source is only read.
// Unreadable sectors are zero-filled in the image and logged. Progress
// returning false pauses the job (state is saved; call again to resume).
ImageResult create_image(BlockDevice& src, const std::string& image_path, const ImageOptions& opt, const ProgressFn& progress);

// Re-hashes an image file and compares with the hash recorded at acquisition.
struct ImageVerify { bool ok = false; std::string computed; std::string expected; std::string error; };
ImageVerify verify_image(const std::string& image_path, const ProgressFn& progress);

} // namespace arsh
