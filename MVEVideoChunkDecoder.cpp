#include "MVEVideoChunkDecoder.h"
#include <stdexcept>
#include <cstring>
#include <iostream>
#include <iomanip>

MVEVideoChunkDecoder::MVEVideoChunkDecoder(uint16_t width, uint16_t height)
    : current_frame{std::vector<uint8_t>(width * height), width, height},
      new_frame{std::vector<uint8_t>(width * height), width, height},
      palette(256 * 3) {
}

MVEVideoChunkDecoder::Output MVEVideoChunkDecoder::decode(const std::vector<uint8_t>& chunk_data) {
    Output output;
    output.video_frame = new_frame;
    output.timer_rate = 0;
    output.audio_enabled = false;

    std::cerr << "Decoding chunk, size: " << chunk_data.size() << " bytes, data: ";
    for (size_t i = 0; i < std::min<size_t>(chunk_data.size(), 20); ++i) {
        std::cerr << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(chunk_data[i]) << " ";
    }
    if (chunk_data.size() > 20) std::cerr << "...";
    std::cerr << std::dec << std::endl;

    size_t offset = 0;
    while (offset + 4 <= chunk_data.size()) {
        uint16_t opcode_len = read_word(chunk_data, offset);
        uint8_t opcode_type = chunk_data[offset + 2];
        uint8_t opcode_version = chunk_data[offset + 3];
        std::cerr << "Processing opcode 0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(opcode_type) << ", version " << static_cast<int>(opcode_version) << ", length " << std::dec << opcode_len << " at offset " << offset << std::endl;

        if (offset + 4 + opcode_len > chunk_data.size()) {
            std::cerr << "Warning: Opcode data exceeds chunk size at offset " << offset << ", opcode type 0x" << std::hex << static_cast<int>(opcode_type) << ", skipping" << std::dec << std::endl;
            break;
        }

        try {
            switch (opcode_type) {
                case 0x02: // Create Timer
                    handle_opcode_02(chunk_data, offset, opcode_len, output);
                    break;
                case 0x04: // Start/Stop Audio
                    output.audio_enabled = true; // Assume start
                    break;
                case 0x07: // Send Buffer to Display
                    handle_opcode_07(chunk_data, offset, opcode_len, opcode_version, output);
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
                    std::cerr << "Skipping unknown opcode 0x13, length " << opcode_len << std::endl;
                    break;
                default:
                    std::cerr << "Warning: Unknown opcode 0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(opcode_type) << ", skipping" << std::dec << std::endl;
                    break;
            }
        } catch (const std::exception& e) {
            std::cerr << "Error processing opcode 0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(opcode_type) << ": " << e.what() << ", continuing" << std::dec << std::endl;
        }
        offset += 4 + opcode_len;
    }

    // Swap buffers
    current_frame = new_frame;
    output.video_frame = new_frame;
    return output;
}

uint16_t MVEVideoChunkDecoder::read_word(const std::vector<uint8_t>& data, size_t offset) {
    if (offset + 1 >= data.size()) {
        throw std::runtime_error("Invalid offset for reading word at offset " + std::to_string(offset));
    }
    return static_cast<uint16_t>(data[offset]) | (static_cast<uint16_t>(data[offset + 1]) << 8);
}

void MVEVideoChunkDecoder::handle_opcode_02(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
    if (len < 6) {
        std::cerr << "Warning: Invalid timer opcode length, expected at least 6, got " << len << ", skipping" << std::endl;
        return;
    }
    uint32_t timer_rate = read_word(data, offset) | (static_cast<uint32_t>(read_word(data, offset + 2)) << 16);
    uint16_t timer_subdivision = read_word(data, offset + 4);
    output.timer_rate = timer_rate * timer_subdivision; // Microseconds per frame
}

void MVEVideoChunkDecoder::handle_opcode_07(const std::vector<uint8_t>& data, size_t offset, uint16_t len, uint8_t version, Output& output) {
    size_t min_len = (version == 0) ? 4 : 6; // Version 0: 4 bytes, Version 1: 6 bytes
    if (len < min_len) {
        std::cerr << "Warning: Invalid palette opcode length, expected at least " << min_len << ", got " << len << ", skipping" << std::endl;
        return;
    }
    uint16_t pal_start = read_word(data, offset);
    uint16_t pal_count = read_word(data, offset + 2);
    size_t data_offset = (version == 0) ? 4 : 6;
    if (version == 1 && len >= 6) {
        uint16_t unknown = read_word(data, offset + 4);
        std::cerr << "Palette opcode version 1, unknown field: 0x" << std::hex << std::setw(4) << std::setfill('0') << unknown << std::dec << std::endl;
    }
    if (pal_count > 256 || pal_start + pal_count > 256) {
        std::cerr << "Warning: Invalid palette parameters, start=" << pal_start << ", count=" << pal_count << ", version=" << static_cast<int>(version) << ", skipping" << std::endl;
        return;
    }
    size_t available_bytes = data.size() - offset - data_offset;
    size_t expected_bytes = pal_count * 3;
    if (available_bytes < expected_bytes) {
        // Use as many bytes as available
        pal_count = static_cast<uint16_t>(available_bytes / 3);
        expected_bytes = pal_count * 3;
        std::cerr << "Warning: Truncating palette update, start=" << pal_start << ", count=" << pal_count << ", version=" << static_cast<int>(version) << ", using " << expected_bytes << " bytes" << std::endl;
    }
    if (pal_count > 0) {
        for (uint16_t i = 0; i < pal_count * 3; ++i) {
            palette[pal_start * 3 + i] = data[offset + data_offset + i];
        }
    }
}

void MVEVideoChunkDecoder::handle_opcode_08(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
    if (len < 6) {
        std::cerr << "Warning: Invalid audio frame length, expected at least 6, got " << len << ", skipping" << std::endl;
        return;
    }
    uint16_t seq_index = read_word(data, offset);
    uint16_t stream_mask = read_word(data, offset + 2);
    uint16_t stream_len = read_word(data, offset + 4);
    output.audio_frame.is_silence = false;
    output.audio_frame.samples.resize(stream_len * (is_stereo ? 2 : 1));

    if (is_compressed) {
        if (offset + 6 + stream_len > data.size()) {
            std::cerr << "Warning: Invalid audio data length, expected " << stream_len << " bytes, available " << (data.size() - offset - 6) << ", skipping" << std::endl;
            return;
        }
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
        if (offset + 6 + stream_len * 2 > data.size()) {
            std::cerr << "Warning: Invalid uncompressed audio data length, expected " << stream_len * 2 << " bytes, available " << (data.size() - offset - 6) << ", skipping" << std::endl;
            return;
        }
        for (uint16_t i = 0; i < stream_len; ++i) {
            output.audio_frame.samples[i] = read_word(data, offset + 6 + i * 2);
        }
    }
}

void MVEVideoChunkDecoder::handle_opcode_09(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
    if (len < 6) {
        std::cerr << "Warning: Invalid silence frame length, expected at least 6, got " << len << ", skipping" << std::endl;
        return;
    }
    uint16_t stream_len = read_word(data, offset + 4);
    output.audio_frame.is_silence = true;
    output.audio_frame.samples.resize(stream_len * (is_stereo ? 2 : 1), 0);
}

void MVEVideoChunkDecoder::handle_opcode_0F(const std::vector<uint8_t>& data, size_t offset, uint16_t len) {
    if (offset + len > data.size()) {
        std::cerr << "Warning: Invalid decoding map length, expected " << len << ", available " << (data.size() - offset) << ", skipping" << std::endl;
        return;
    }
    decoding_map.assign(data.begin() + offset, data.begin() + offset + len);
}

void MVEVideoChunkDecoder::handle_opcode_11(const std::vector<uint8_t>& data, size_t offset, uint16_t len) {
    size_t map_idx = 0;
    size_t data_idx = offset;
    for (uint16_t y = 0; y < new_frame.height; y += 8) {
        for (uint16_t x = 0; x < new_frame.width; x += 8) {
            if (map_idx >= decoding_map.size() * 2) {
                std::cerr << "Warning: Decoding map too short, needed " << map_idx + 1 << ", available " << decoding_map.size() * 2 << ", stopping video decode" << std::endl;
                return;
            }
            uint8_t encoding = (decoding_map[map_idx / 2] >> (4 * (map_idx % 2))) & 0x0F;
            map_idx++;
            decode_block(x, y, encoding, data, data_idx);
        }
    }
}

void MVEVideoChunkDecoder::decode_block(uint16_t x, uint16_t y, uint8_t encoding, const std::vector<uint8_t>& data, size_t& data_idx) {
    switch (encoding) {
        case 0x0: // Copy from current frame
            copy_block(x, y, current_frame);
            break;
        case 0x1: // Unmodified (same as 2 frames ago)
            // No-op
            break;
        case 0x2: // Copy from new frame, offset
            if (data_idx >= data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0x2, stopping" << std::endl;
                return;
            }
            decode_block_02(x, y, data[data_idx++]);
            break;
        case 0x3: // Copy from new frame, negated offset
            if (data_idx >= data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0x3, stopping" << std::endl;
                return;
            }
            decode_block_03(x, y, data[data_idx++]);
            break;
        case 0x4: // Copy from current frame, symmetric offset
            if (data_idx >= data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0x4, stopping" << std::endl;
                return;
            }
            decode_block_04(x, y, data[data_idx++]);
            break;
        case 0x5: // Copy from current frame, larger offset
            if (data_idx + 1 >= data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0x5, stopping" << std::endl;
                return;
            }
            decode_block_05(x, y, data[data_idx], data[data_idx + 1]);
            data_idx += 2;
            break;
        case 0x6: // Unsupported encoding (seen in IPLOGO.MVE)
            std::cerr << "Warning: Unsupported encoding 0x6, stopping" << std::endl;
            return;
        case 0x7: // Patterned block (2 pixels)
            decode_block_07(x, y, data, data_idx);
            break;
        case 0x8: // Patterned block (4 quadrants)
            decode_block_08(x, y, data, data_idx);
            break;
        case 0x9: // Unsupported encoding (seen in IPLOGO.MVE)
            std::cerr << "Warning: Unsupported encoding 0x9, stopping" << std::endl;
            return;
        case 0xa: // Unsupported encoding (seen in IPLOGO.MVE)
            std::cerr << "Warning: Unsupported encoding 0xa, stopping" << std::endl;
            return;
        case 0xb: // Raw 8x8 pixels
            if (data_idx + 64 > data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0xb, expected 64, available " << (data.size() - data_idx) << ", stopping" << std::endl;
                return;
            }
            copy_raw_block(x, y, data, data_idx, 64, 1, 1);
            data_idx += 64;
            break;
        case 0xc: // Raw 2x2 blocks
            if (data_idx + 16 > data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0xc, expected 16, available " << (data.size() - data_idx) << ", stopping" << std::endl;
                return;
            }
            copy_raw_block(x, y, data, data_idx, 16, 2, 2);
            data_idx += 16;
            break;
        case 0xd: // Raw 4x4 blocks
            if (data_idx + 4 > data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0xd, expected 4, available " << (data.size() - data_idx) << ", stopping" << std::endl;
                return;
            }
            copy_raw_block(x, y, data, data_idx, 4, 4, 4);
            data_idx += 4;
            break;
        case 0xe: // Solid block
            if (data_idx >= data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0xe, stopping" << std::endl;
                return;
            }
            fill_block(x, y, data[data_idx++]);
            break;
        case 0xf: // Dithered block
            if (data_idx + 1 >= data.size()) {
                std::cerr << "Warning: Invalid data offset for encoding 0xf, stopping" << std::endl;
                return;
            }
            fill_dithered_block(x, y, data[data_idx], data[data_idx + 1]);
            data_idx += 2;
            break;
        default:
            std::cerr << "Warning: Unsupported encoding 0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(encoding) << ", stopping" << std::endl;
            return;
    }
}

void MVEVideoChunkDecoder::copy_block(uint16_t x, uint16_t y, const Frame& src) {
    for (uint16_t dy = 0; dy < 8; ++dy) {
        for (uint16_t dx = 0; dx < 8; ++dx) {
            if (x + dx < new_frame.width && y + dy < new_frame.height) {
                new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] =
                    src.pixels[(y + dy) * src.width + (x + dx)];
            }
        }
    }
}

void MVEVideoChunkDecoder::decode_block_02(uint16_t x, uint16_t y, uint8_t b) {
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

void MVEVideoChunkDecoder::decode_block_03(uint16_t x, uint16_t y, uint8_t b) {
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

void MVEVideoChunkDecoder::decode_block_04(uint16_t x, uint16_t y, uint8_t b) {
    int8_t dx = -8 + (b & 0x0F);
    int8_t dy = -8 + ((b >> 4) & 0x0F);
    copy_block_offset(x, y, dx, dy, current_frame);
}

void MVEVideoChunkDecoder::decode_block_05(uint16_t x, uint16_t y, uint8_t dx, uint8_t dy) {
    copy_block_offset(x, y, static_cast<int8_t>(dx), static_cast<int8_t>(dy), current_frame);
}

void MVEVideoChunkDecoder::copy_block_offset(uint16_t x, uint16_t y, int8_t dx, int8_t dy, const Frame& src) {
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

void MVEVideoChunkDecoder::decode_block_07(uint16_t x, uint16_t y, const std::vector<uint8_t>& data, size_t& data_idx) {
    if (data_idx + 2 > data.size()) {
        std::cerr << "Warning: Invalid data offset for encoding 0x7, stopping" << std::endl;
        return;
    }
    uint8_t p0 = data[data_idx++];
    uint8_t p1 = data[data_idx++];
    if (p0 <= p1) {
        if (data_idx + 8 > data.size()) {
            std::cerr << "Warning: Invalid data offset for encoding 0x7, expected 8, available " << (data.size() - data_idx) << ", stopping" << std::endl;
            return;
        }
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
        if (data_idx + 2 > data.size()) {
            std::cerr << "Warning: Invalid data offset for encoding 0x7, expected 2, available " << (data.size() - data_idx) << ", stopping" << std::endl;
            return;
        }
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

void MVEVideoChunkDecoder::decode_block_08(uint16_t x, uint16_t y, const std::vector<uint8_t>& data, size_t& data_idx) {
    if (data_idx + 2 > data.size()) {
        std::cerr << "Warning: Invalid data offset for encoding 0x8, stopping" << std::endl;
        return;
    }
    uint8_t p0 = data[data_idx++];
    uint8_t p1 = data[data_idx++];
    if (p0 <= p1) {
        if (data_idx + 14 > data.size()) {
            std::cerr << "Warning: Invalid data offset for encoding 0x8, expected 14, available " << (data.size() - data_idx) << ", stopping" << std::endl;
            return;
        }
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
        if (data_idx + 10 > data.size()) {
            std::cerr << "Warning: Invalid data offset for encoding 0x8, expected 10, available " << (data.size() - data_idx) << ", stopping" << std::endl;
            return;
        }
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

void MVEVideoChunkDecoder::copy_raw_block(uint16_t x, uint16_t y, const std::vector<uint8_t>& data, size_t data_idx, size_t count, uint16_t block_width, uint16_t block_height) {
    for (uint16_t dy = 0; dy < 8; dy += block_height) {
        for (uint16_t dx = 0; dx < 8; dx += block_width) {
            if (data_idx + (dy / block_height) * (8 / block_width) + (dx / block_width) < data.size()) {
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
}

void MVEVideoChunkDecoder::fill_block(uint16_t x, uint16_t y, uint8_t pixel) {
    for (uint16_t dy = 0; dy < 8; ++dy) {
        for (uint16_t dx = 0; dx < 8; ++dx) {
            if (x + dx < new_frame.width && y + dy < new_frame.height) {
                new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
            }
        }
    }
}

void MVEVideoChunkDecoder::fill_dithered_block(uint16_t x, uint16_t y, uint8_t p0, uint8_t p1) {
    for (uint16_t dy = 0; dy < 8; ++dy) {
        for (uint16_t dx = 0; dx < 8; ++dx) {
            if (x + dx < new_frame.width && y + dy < new_frame.height) {
                new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = ((dx + dy) % 2) ? p1 : p0;
            }
        }
    }
}