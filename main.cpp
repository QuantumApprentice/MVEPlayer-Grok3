#include "MVEVideoChunkDecoder.h"
#include <fstream>
#include <iostream>
#include <vector>
#include <stdexcept>
#include <string>

// Function to read a word (16-bit, little-endian)
uint16_t read_word(const std::vector<uint8_t>& data, size_t offset) {
    if (offset + 1 >= data.size()) {
        throw std::runtime_error("Invalid offset for reading word");
    }
    return static_cast<uint16_t>(data[offset]) | (static_cast<uint16_t>(data[offset + 1]) << 8);
}

// Function to validate MVE header and extract dimensions (simplified)
bool read_mve_header(std::ifstream& file, uint16_t& width, uint16_t& height) {
    // Read header (20 bytes + 6 bytes)
    char header[20];
    file.read(header, 20);
    if (file.gcount() != 20 || std::string(header, 20) != "Interplay MVE File\x1A\0") {
        return false;
    }
    std::vector<uint8_t> params(6);
    file.read(reinterpret_cast<char*>(params.data()), 6);
    if (file.gcount() != 6 || params[0] != 0x1A || params[1] != 0x00 || params[2] != 0x01 || params[3] != 0x00 ||
        params[4] != 0x33 || params[5] != 0x11) {
        return false;
    }

    // Assume next chunk is video init (type 0x0002) with opcode 0x05
    while (file) {
        std::vector<uint8_t> chunk_header(4);
        file.read(reinterpret_cast<char*>(chunk_header.data()), 4);
        if (file.gcount() != 4) break;
        uint16_t chunk_len = read_word(chunk_header, 0);
        uint16_t chunk_type = read_word(chunk_header, 2);
        if (chunk_type == 0x0002) {
            std::vector<uint8_t> chunk_data(chunk_len);
            file.read(reinterpret_cast<char*>(chunk_data.data()), chunk_len);
            if (file.gcount() != chunk_len) break;
            // Look for opcode 0x05 (Initialize Video Buffer)
            size_t offset = 0;
            while (offset + 4 <= chunk_data.size()) {
                uint16_t opcode_len = read_word(chunk_data, offset);
                uint8_t opcode_type = chunk_data[offset + 2];
                uint8_t opcode_version = chunk_data[offset + 3];
                if (opcode_type == 0x05 && opcode_version <= 2 && offset + 4 + 4 <= chunk_data.size()) {
                    width = read_word(chunk_data, offset + 4);
                    height = read_word(chunk_data, offset + 6);
                    return true;
                }
                offset += 4 + opcode_len;
            }
        } else {
            file.seekg(chunk_len, std::ios::cur); // Skip non-video-init chunk
        }
    }
    return false;
}

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <mve_file>" << std::endl;
        // Use hardcoded test chunk if no file provided
        std::cout << "No file provided, using test chunk" << std::endl;

        // Hardcoded test chunk (type 0x0003) for a 16x16 frame
        // Contains opcode 0x0F (decoding map) and 0x11 (video data, encoding 0x0e - solid block)
        std::vector<uint8_t> test_chunk = {
            // Chunk header: length=20, type=0x0003
            0x14, 0x00, 0x03, 0x00,
            // Opcode 0x0F: length=2, version=0, decoding map (4 blocks, all encoding 0x0e)
            0x02, 0x00, 0x0F, 0x00, 0xEE, 0xEE,
            // Opcode 0x11: length=4, version=0, 4 solid blocks with pixel value 0xFF
            0x04, 0x00, 0x11, 0x00, 0xFF, 0xFF, 0xFF, 0xFF
        };

        try {
            MVEVideoChunkDecoder decoder(16, 16); // 16x16 frame
            auto output = decoder.decode(test_chunk);

            // Output frame as ASCII (for simplicity, use 'X' for pixel value 0xFF, '.' for others)
            std::cout << "Decoded frame (" << output.video_frame.width << "x" << output.video_frame.height << "):\n";
            for (uint16_t y = 0; y < output.video_frame.height; ++y) {
                for (uint16_t x = 0; x < output.video_frame.width; ++x) {
                    std::cout << (output.video_frame.pixels[y * output.video_frame.width + x] == 0xFF ? 'X' : '.');
                }
                std::cout << '\n';
            }
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            return 1;
        }
        return 0;
    }

    // Read MVE file
    std::ifstream file(argv[1], std::ios::binary);
    if (!file) {
        std::cerr << "Failed to open file: " << argv[1] << std::endl;
        return 1;
    }

    // Read and validate header, get dimensions
    uint16_t width = 0, height = 0;
    if (!read_mve_header(file, width, height)) {
        std::cerr << "Invalid MVE file or no video init chunk found" << std::endl;
        return 1;
    }
    std::cout << "Video dimensions: " << width << "x" << height << std::endl;

    // Initialize decoder
    MVEVideoChunkDecoder decoder(width, height);
    int frame_count = 0;

    // Process chunks
    while (file) {
        std::vector<uint8_t> chunk_header(4);
        file.read(reinterpret_cast<char*>(chunk_header.data()), 4);
        if (file.gcount() != 4) break;

        uint16_t chunk_len = read_word(chunk_header, 0);
        uint16_t chunk_type = read_word(chunk_header, 2);
        if (chunk_type == 0x0003) { // Video chunk
            std::vector<uint8_t> chunk_data(chunk_len);
            file.read(reinterpret_cast<char*>(chunk_data.data()), chunk_len);
            if (file.gcount() != chunk_len) {
                std::cerr << "Incomplete chunk data" << std::endl;
                break;
            }

            try {
                auto output = decoder.decode(chunk_data);
                // Output frame (simplified: print dimensions and first few pixels)
                std::cout << "Frame " << frame_count++ << ": ";
                for (size_t i = 0; i < std::min<size_t>(10, output.video_frame.pixels.size()); ++i) {
                    std::cout << std::hex << static_cast<int>(output.video_frame.pixels[i]) << " ";
                }
                std::cout << "... (total " << output.video_frame.pixels.size() << " pixels)\n";
                std::cout << std::dec;
                if (output.timer_rate > 0) {
                    std::cout << "Frame rate: " << (1000000.0 / output.timer_rate) << " fps\n";
                }
            } catch (const std::exception& e) {
                std::cerr << "Error decoding frame: " << e.what() << std::endl;
                break;
            }
        } else {
            file.seekg(chunk_len, std::ios::cur); // Skip non-video chunks
        }
    }

    file.close();
    std::cout << "Processed " << frame_count << " video frames" << std::endl;
    return 0;
}