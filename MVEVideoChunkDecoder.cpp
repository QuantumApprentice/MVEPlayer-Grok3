#include <cstdint>
#include <vector>
#include <stdexcept>
#include <array>
#include <cstring>

class MVEVideoChunkDecoder {
public:
    struct Frame {
        std::vector<uint8_t> pixels; // 8-bit palette indices
        uint16_t width;
        uint16_t height;
    };

    struct AudioFrame {
        std::vector<int16_t> samples; // Decompressed audio samples
        bool is_silence;
    };

    struct Output {
        Frame video_frame;
        AudioFrame audio_frame;
        uint32_t timer_rate; // In microseconds
        bool audio_enabled;
    };

private:
    // Delta table for audio decompression
    static constexpr std::array<int32_t, 256> delta_table = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
        16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
        32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 47, 51, 56, 61,
        66, 72, 79, 86, 94, 102, 112, 122, 133, 145, 158, 173, 189, 206, 225, 245,
        267, 292, 318, 348, 379, 414, 452, 493, 538, 587, 640, 699, 763, 832, 908, 991,
        1081, 1180, 1288, 1405, 1534, 1673, 1826, 1993, 2175, 2373, 2590, 2826, 3084, 3365, 3672, 4008,
        4373, 4772, 5208, 5683, 6202, 6767, 7385, 8059, 8794, 9597, 10472, 11428, 12471, 13609, 14851, 16206,
        17685, 19298, 21060, 22981, 25078, 27367, 29864, 32589, -29973, -26728, -23186, -19322, -15105, -10503, -5481, -1,
        1, 1, 5481, 10503, 15105, 19322, 23186, 26728, 29973, -32589, -29864, -27367, -25078, -22981, -21060, -19298,
        -17685, -16206, -14851, -13609, -12471, -11428, -10472, -9597, -8794, -8059, -7385, -6767, -6202, -5683, -5208, -4772,
        -4373, -4008, -3672, -3365, -3084, -2826, -2590, -2373, -2175, -1993, -1826, -1673, -1534, -1405, -1288, -1180,
        -1081, -991, -908, -832, -763, -699, -640, -587, -538, -493, -452, -414, -379, -348, -318, -292,
        -267, -245, -225, -206, -189, -173, -158, -145, -133, -122, -112, -102, -94, -86, -79, -72,
        -66, -61, -56, -51, -47, -43, -42, -41, -40, -39, -38, -37, -36, -35, -34, -33,
        -32, -31, -30, -29, -28, -27, -26, -25, -24, -23, -22, -21, -20, -19, -18, -17,
        -16, -15, -14, -13, -12, -11, -10, -9, -8, -7, -6, -5, -4, -3, -2, -1
    };

    std::vector<uint8_t> decoding_map; // From opcode 0x0F
    Frame current_frame; // Previous frame for double-buffering
    Frame new_frame; // Frame being constructed
    std::vector<uint8_t> palette; // 256 entries, 3 bytes each (RGB)
    int16_t last_left_sample = 0; // For audio delta decoding
    int16_t last_right_sample = 0; // For audio delta decoding
    bool is_stereo = true; // Assumption: stereo audio
    bool is_compressed = true; // Assumption: compressed audio

public:
    MVEVideoChunkDecoder(uint16_t width, uint16_t height)
        : current_frame{std::vector<uint8_t>(width * height), width, height},
          new_frame{std::vector<uint8_t>(width * height), width, height},
          palette(256 * 3) {
    }

    Output decode(const std::vector<uint8_t>& chunk_data) {
        Output output;
        output.video_frame = new_frame;
        output.timer_rate = 0;
        output.audio_enabled = false;

        size_t offset = 0;
        while (offset < chunk_data.size()) {
            if (offset + 4 > chunk_data.size()) {
                throw std::runtime_error("Incomplete opcode header");
            }

            uint16_t opcode_len = read_word(chunk_data, offset);
            uint8_t opcode_type = chunk_data[offset + 2];
            uint8_t opcode_version = chunk_data[offset + 3];
            offset += 4;

            if (offset + opcode_len > chunk_data.size()) {
                throw std::runtime_error("Opcode data exceeds chunk size");
            }

            switch (opcode_type) {
                case 0x02: // Create Timer
                    handle_opcode_02(chunk_data, offset, opcode_len, output);
                    break;
                case 0x04: // Start/Stop Audio
                    output.audio_enabled = true; // Assume start
                    break;
                case 0x07: // Send Buffer to Display
                    handle_opcode_07(chunk_data, offset, opcode_len, output);
                    break;
                case 0x08: // Audio Frame (data)
                    handle_opcode_08(chunk_data, offset, opcode_len, output);
                    break;
                case 0x09: // Audio Frame (silence)
                    handle_opcode_09(chunk_data, offset, opcode_len, output);
                    break;
                case 0x0F: // Set Decoding Map
                    handle_opcode_0F(chunk_data, offset, opcode_len);
                    break;
                case 0x11: // Video Data
                    handle_opcode_11(chunk_data, offset, opcode_len);
                    break;
                case 0x13: // Unknown
                    // Skip 0x84 bytes (log for debugging)
                    break;
                default:
                    throw std::runtime_error("Unknown opcode: " + std::to_string(opcode_type));
            }
            offset += opcode_len;
        }

        // Swap buffers
        current_frame = new_frame;
        output.video_frame = new_frame;
        return output;
    }

private:
    uint16_t read_word(const std::vector<uint8_t>& data, size_t offset) {
        return static_cast<uint16_t>(data[offset]) | (static_cast<uint16_t>(data[offset + 1]) << 8);
    }

    void handle_opcode_02(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
        if (len < 6) throw std::runtime_error("Invalid timer opcode length");
        uint32_t timer_rate = read_word(data, offset) | (static_cast<uint32_t>(read_word(data, offset + 2)) << 16);
        uint16_t timer_subdivision = read_word(data, offset + 4);
        output.timer_rate = timer_rate * timer_subdivision; // Microseconds per frame
    }

    void handle_opcode_07(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
        if (len < 4) throw std::runtime_error("Invalid palette opcode length");
        uint16_t pal_start = read_word(data, offset);
        uint16_t pal_count = read_word(data, offset + 2);
        if (offset + 4 + pal_count * 3 > data.size()) {
            throw std::runtime_error("Invalid palette data length");
        }
        for (uint16_t i = 0; i < pal_count * 3; ++i) {
            palette[pal_start * 3 + i] = data[offset + 4 + i];
        }
    }

    void handle_opcode_08(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
        if (len < 6) throw std::runtime_error("Invalid audio frame length");
        uint16_t seq_index = read_word(data, offset);
        uint16_t stream_mask = read_word(data, offset + 2);
        uint16_t stream_len = read_word(data, offset + 4);
        output.audio_frame.is_silence = false;
        output.audio_frame.samples.resize(stream_len * (is_stereo ? 2 : 1));

        if (is_compressed) {
            for (uint16_t i = 0; i < stream_len; ++i) {
                uint8_t delta_idx = data[offset + 6 + i];
                int16_t delta = delta_table[delta_idx];
                if (is_stereo) {
                    if (i % 2 == 0) { // Left channel
                        last_left_sample += delta;
                        output.audio_frame.samples[i] = last_left_sample;
                    } else { // Right channel
                        last_right_sample += delta;
                        output.audio_frame.samples[i] = last_right_sample;
                    }
                } else {
                    last_left_sample += delta;
                    output.audio_frame.samples[i] = last_left_sample;
                }
            }
        } else {
            // Uncompressed: copy directly (assuming 16-bit samples)
            for (uint16_t i = 0; i < stream_len; ++i) {
                output.audio_frame.samples[i] = read_word(data, offset + 6 + i * 2);
            }
        }
    }

    void handle_opcode_09(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
        if (len < 6) throw std::runtime_error("Invalid silence frame length");
        uint16_t stream_len = read_word(data, offset + 4);
        output.audio_frame.is_silence = true;
        output.audio_frame.samples.resize(stream_len * (is_stereo ? 2 : 1), 0);
    }

    void handle_opcode_0F(const std::vector<uint8_t>& data, size_t offset, uint16_t len) {
        decoding_map.assign(data.begin() + offset, data.begin() + offset + len);
    }

    void handle_opcode_11(const std::vector<uint8_t>& data, size_t offset, uint16_t len) {
        size_t map_idx = 0;
        size_t data_idx = offset;
        for (uint16_t y = 0; y < new_frame.height; y += 8) {
            for (uint16_t x = 0; x < new_frame.width; x += 8) {
                if (map_idx >= decoding_map.size()) {
                    throw std::runtime_error("Decoding map too short");
                }
                uint8_t encoding = (decoding_map[map_idx / 2] >> (4 * (map_idx % 2))) & 0x0F;
                map_idx++;
                decode_block(x, y, encoding, data, data_idx);
            }
        }
    }

    void decode_block(uint16_t x, uint16_t y, uint8_t encoding, const std::vector<uint8_t>& data, size_t& data_idx) {
        switch (encoding) {
            case 0x0: // Copy from current frame
                copy_block(x, y, current_frame);
                break;
            case 0x1: // Unmodified (same as 2 frames ago)
                // No-op
                break;
            case 0x2: // Copy from new frame, offset
                if (data_idx >= data.size()) throw std::runtime_error("Invalid data offset");
                decode_block_02(x, y, data[data_idx++]);
                break;
            case 0x3: // Copy from new frame, negated offset
                if (data_idx >= data.size()) throw std::runtime_error("Invalid data offset");
                decode_block_03(x, y, data[data_idx++]);
                break;
            case 0x4: // Copy from current frame, symmetric offset
                if (data_idx >= data.size()) throw std::runtime_error("Invalid data offset");
                decode_block_04(x, y, data[data_idx++]);
                break;
            case 0x5: // Copy from current frame, larger offset
                if (data_idx + 1 >= data.size()) throw std::runtime_error("Invalid data offset");
                decode_block_05(x, y, data[data_idx], data[data_idx + 1]);
                data_idx += 2;
                break;
            case 0x7: // Patterned block (2 pixels)
                decode_block_07(x, y, data, data_idx);
                break;
            case 0x8: // Patterned block (4 quadrants)
                decode_block_08(x, y, data, data_idx);
                break;
            case 0xb: // Raw 8x8 pixels
                if (data_idx + 64 > data.size()) throw std::runtime_error("Invalid data offset");
                copy_raw_block(x, y, data, data_idx, 64, 1, 1);
                data_idx += 64;
                break;
            case 0xc: // Raw 2x2 blocks
                if (data_idx + 16 > data.size()) throw std::runtime_error("Invalid data offset");
                copy_raw_block(x, y, data, data_idx, 16, 2, 2);
                data_idx += 16;
                break;
            case 0xd: // Raw 4x4 blocks
                if (data_idx + 4 > data.size()) throw std::runtime_error("Invalid data offset");
                copy_raw_block(x, y, data, data_idx, 4, 4, 4);
                data_idx += 4;
                break;
            case 0xe: // Solid block
                if (data_idx >= data.size()) throw std::runtime_error("Invalid data offset");
                fill_block(x, y, data[data_idx++]);
                break;
            case 0xf: // Dithered block
                if (data_idx + 1 >= data.size()) throw std::runtime_error("Invalid data offset");
                fill_dithered_block(x, y, data[data_idx], data[data_idx + 1]);
                data_idx += 2;
                break;
            default:
                throw std::runtime_error("Unsupported encoding: " + std::to_string(encoding));
        }
    }

    void copy_block(uint16_t x, uint16_t y, const Frame& src) {
        for (uint16_t dy = 0; dy < 8; ++dy) {
            for (uint16_t dx = 0; dx < 8; ++dx) {
                if (x + dx < new_frame.width && y + dy < new_frame.height) {
                    new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] =
                        src.pixels[(y + dy) * src.width + (x + dx)];
                }
            }
        }
    }

    void decode_block_02(uint16_t x, uint16_t y, uint8_t b) {
        int8_t dx, dy;
        if (b < 56) {
            dx = 8 + (b % 7);
            dy = b / 7;
        } else {
            dx = -14 + ((b - 56) % 29);
            dy = 8 + ((b - 56) / 29);
        }
        copy_block_offset(x, y, dx, dy, new_frame);
    }

    void decode_block_03(uint16_t x, uint16_t y, uint8_t b) {
        int8_t dx, dy;
        if (b < 56) {
            dx = -(8 + (b % 7));
            dy = -(b / 7);
        } else {
            dx = -(-14 + ((b - 56) % 29));
            dy = -(8 + ((b - 56) / 29));
        }
        copy_block_offset(x, y, dx, dy, new_frame);
    }

    void decode_block_04(uint16_t x, uint16_t y, uint8_t b) {
        int8_t dx = -8 + (b & 0x0F);
        int8_t dy = -8 + ((b >> 4) & 0x0F);
        copy_block_offset(x, y, dx, dy, current_frame);
    }

    void decode_block_05(uint16_t x, uint16_t y, uint8_t dx, uint8_t dy) {
        copy_block_offset(x, y, static_cast<int8_t>(dx), static_cast<int8_t>(dy), current_frame);
    }

    void copy_block_offset(uint16_t x, uint16_t y, int8_t dx, int8_t dy, const Frame& src) {
        for (uint16_t dy2 = 0; dy2 < 8; ++dy2) {
            for (uint16_t dx2 = 0; dx2 < 8; ++dx2) {
                int src_x = x + dx + dx2;
                int src_y = y + dy + dy2;
                if (src_x >= 0 && src_x < src.width && src_y >= 0 && src_y < src.height &&
                    x + dx2 < new_frame.width && y + dy2 < new_frame.height) {
                    new_frame.pixels[(y + dy2) * new_frame.width + (x + dx2)] =
                        src.pixels[src_y * src.width + src_x];
                }
            }
        }
    }

    void decode_block_07(uint16_t x, uint16_t y, const std::vector<uint8_t>& data, size_t& data_idx) {
        if (data_idx + 2 > data.size()) throw std::runtime_error("Invalid data offset");
        uint8_t p0 = data[data_idx++];
        uint8_t p1 = data[data_idx++];
        if (p0 <= p1) {
            if (data_idx + 8 > data.size()) throw std::runtime_error("Invalid data offset");
            for (uint16_t dy = 0; dy < 8; ++dy) {
                uint8_t bits = data[data_idx++];
                for (uint16_t dx = 0; dx < 8; ++dx) {
                    if (x + dx < new_frame.width && y + dy < new_frame.height) {
                        new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] =
                            (bits & (1 << (7 - dx))) ? p1 : p0;
                    }
                }
            }
        } else {
            if (data_idx + 2 > data.size()) throw std::runtime_error("Invalid data offset");
            uint8_t b0 = data[data_idx++];
            uint8_t b1 = data[data_idx++];
            for (uint16_t dy = 0; dy < 8; dy += 2) {
                for (uint16_t dx = 0; dx < 8; dx += 2) {
                    uint8_t bit = ((b0 >> (3 - (dx / 2))) & 1) | (((b1 >> (3 - (dx / 2))) & 1) << 1);
                    uint8_t pixel = (bit & 1) ? p1 : p0;
                    for (uint16_t dy2 = 0; dy2 < 2; ++dy2) {
                        for (uint16_t dx2 = 0; dx2 < 2; ++dx2) {
                            if (x + dx + dx2 < new_frame.width && y + dy + dy2 < new_frame.height) {
                                new_frame.pixels[(y + dy + dy2) * new_frame.width + (x + dx + dx2)] = pixel;
                            }
                        }
                    }
                }
            }
        }
    }

    void decode_block_08(uint16_t x, uint16_t y, const std::vector<uint8_t>& data, size_t& data_idx) {
        if (data_idx + 2 > data.size()) throw std::runtime_error("Invalid data offset");
        uint8_t p0 = data[data_idx++];
        uint8_t p1 = data[data_idx++];
        if (p0 <= p1) {
            if (data_idx + 14 > data.size()) throw std::runtime_error("Invalid data offset");
            std::array<uint8_t, 4> pixels = {p0, p1, data[data_idx], data[data_idx + 2]};
            std::array<uint16_t, 4> bits;
            for (int i = 0; i < 4; ++i) {
                bits[i] = read_word(data, data_idx + 4 + i * 2);
            }
            data_idx += 14;
            for (uint16_t dy = 0; dy < 4; ++dy) {
                for (uint16_t dx = 0; dx < 4; ++dx) {
                    uint8_t pixel = pixels[(bits[dy / 4] >> (15 - dx)) & 1];
                    for (uint16_t dy2 = 0; dy2 < 2; ++dy2) {
                        for (uint16_t dx2 = 0; dx2 < 2; ++dx2) {
                            if (x + dx * 2 + dx2 < new_frame.width && y + dy * 2 + dy2 < new_frame.height) {
                                new_frame.pixels[(y + dy * 2 + dy2) * new_frame.width + (x + dx * 2 + dx2)] = pixel;
                            }
                        }
                    }
                }
            }
        } else {
            if (data_idx + 10 > data.size()) throw std::runtime_error("Invalid data offset");
            uint8_t b0 = data[data_idx++], b1 = data[data_idx++], b2 = data[data_idx++], b3 = data[data_idx++];
            uint8_t p2 = data[data_idx++], p3 = data[data_idx++];
            uint8_t b4 = data[data_idx++], b5 = data[data_idx++], b6 = data[data_idx++], b7 = data[data_idx++];
            if (p2 <= p3) {
                // Left-right split
                for (uint16_t dy = 0; dy < 8; ++dy) {
                    for (uint16_t dx = 0; dx < 4; ++dx) {
                        uint8_t pixel = (b0 >> (7 - dx)) & 1 ? p1 : p0;
                        if (x + dx < new_frame.width && y + dy < new_frame.height) {
                            new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                        }
                    }
                    for (uint16_t dx = 4; dx < 8; ++dx) {
                        uint8_t pixel = (b4 >> (7 - (dx - 4))) & 1 ? p3 : p2;
                        if (x + dx < new_frame.width && y + dy < new_frame.height) {
                            new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                        }
                    }
                }
            } else {
                // Top-bottom split
                for (uint16_t dy = 0; dy < 4; ++dy) {
                    for (uint16_t dx = 0; dx < 8; ++dx) {
                        uint8_t pixel = (b0 >> (7 - dx)) & 1 ? p1 : p0;
                        if (x + dx < new_frame.width && y + dy < new_frame.height) {
                            new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                        }
                    }
                }
                for (uint16_t dy = 4; dy < 8; ++dy) {
                    for (uint16_t dx = 0; dx < 8; ++dx) {
                        uint8_t pixel = (b4 >> (7 - dx)) & 1 ? p3 : p2;
                        if (x + dx < new_frame.width && y + dy < new_frame.height) {
                            new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                        }
                    }
                }
            }
        }
    }

    void copy_raw_block(uint16_t x, uint16_t y, const std::vector<uint8_t>& data, size_t data_idx, size_t count, uint16_t block_width, uint16_t block_height) {
        for (uint16_t dy = 0; dy < 8; dy += block_height) {
            for (uint16_t dx = 0; dx < 8; dx += block_width) {
                uint8_t pixel = data[data_idx + (dy / block_height) * (8 / block_width) + (dx / block_width)];
                for (uint16_t dy2 = 0; dy2 < block_height; ++dy2) {
                    for (uint16_t dx2 = 0; dx2 < block_width; ++dx2) {
                        if (x + dx + dx2 < new_frame.width && y + dy + dy2 < new_frame.height) {
                            new_frame.pixels[(y + dy + dy2) * new_frame.width + (x + dx + dx2)] = pixel;
                        }
                    }
                }
            }
        }
    }

    void fill_block(uint16_t x, uint16_t y, uint8_t pixel) {
        for (uint16_t dy = 0; dy < 8; ++dy) {
            for (uint16_t dx = 0; dx < 8; ++dx) {
                if (x + dx < new_frame.width && y + dy < new_frame.height) {
                    new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                }
            }
        }
    }

    void fill_dithered_block(uint16_t x, uint16_t y, uint8_t p0, uint8_t p1) {
        for (uint16_t dy = 0; dy < 8; ++dy) {
            for (uint16_t dx = 0; dx < 8; ++dx) {
                if (x + dx < new_frame.width && y + dy < new_frame.height) {
                    new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = ((dx + dy) % 2) ? p1 : p0;
                }
            }
        }
    }
};