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

    std::cerr << "Decoding video chunk, size: " << chunk_data.size() << " bytes" << std::endl;

    size_t offset = 0;
    while (offset + 4 <= chunk_data.size()) {
        uint16_t opcode_len = read_word(chunk_data, offset);
        uint8_t opcode_type = chunk_data[offset + 2];
        uint8_t opcode_version = chunk_data[offset + 3];

        if (offset + 4 + opcode_len > chunk_data.size()) {
            std::cerr << "Error: Opcode data exceeds chunk size at offset " << offset
                      << ", type 0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(opcode_type)
                      << ", skipping chunk" << std::dec << std::endl;
            break;
        }

        try {
            switch (opcode_type) {
                case 0x02: // Create Timer
                    handle_opcode_02(chunk_data, offset + 4, opcode_len, output);
                    break;
                case 0x04: // Start/Stop Audio
                    output.audio_enabled = true;
                    break;
                case 0x07: // Send Buffer to Display
                    handle_opcode_07(chunk_data, offset + 4, opcode_len, opcode_version, output);
                    break;
                case 0x08: // Audio Frame (data)
                    handle_opcode_08(chunk_data, offset + 4, opcode_len, output);
                    break;
                case 0x09: // Audio Frame (silence)
                    handle_opcode_09(chunk_data, offset + 4, opcode_len, output);
                    break;
                case 0x0F: // Set Decoding Map
                    handle_opcode_0F(chunk_data, offset + 4, opcode_len);
                    break;
                case 0x11: // Video Data
                    handle_opcode_11(chunk_data, offset + 4, opcode_len);
                    break;
                case 0x13: // Unknown
                    std::cerr << "Skipping opcode 0x13, length " << opcode_len << std::endl;
                    break;
                default:
                    std::cerr << "Warning: Unknown opcode 0x" << std::hex << std::setw(2) << std::setfill('0')
                              << static_cast<int>(opcode_type) << ", skipping" << std::dec << std::endl;
                    break;
            }
        } catch (const std::exception& e) {
            std::cerr << "Error processing opcode 0x" << std::hex << std::setw(2) << std::setfill('0')
                      << static_cast<int>(opcode_type) << ": " << e.what() << ", continuing" << std::dec << std::endl;
        }
        offset += 4 + opcode_len;
    }

    current_frame = new_frame;
    output.video_frame = new_frame;
    return output;
}

void MVEVideoChunkDecoder::handle_opcode_02(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
    if (len < 6) {
        throw std::runtime_error("Invalid timer opcode length: " + std::to_string(len));
    }
    uint32_t timer_rate = read_word(data, offset) | (static_cast<uint32_t>(read_word(data, offset + 2)) << 16);
    uint16_t timer_subdivision = read_word(data, offset + 4);
    output.timer_rate = timer_rate * timer_subdivision;
    std::cerr << "Timer set: rate=" << timer_rate << ", subdivision=" << timer_subdivision
              << ", frame interval=" << output.timer_rate << " us" << std::endl;
}

void MVEVideoChunkDecoder::handle_opcode_07(const std::vector<uint8_t>& data, size_t offset, uint16_t len, uint8_t version, Output& output) {
    size_t min_len = (version == 0) ? 4 : 6;
    if (len < min_len) {
        throw std::runtime_error("Invalid palette opcode length: " + std::to_string(len));
    }
    uint16_t pal_start = read_word(data, offset);
    uint16_t pal_count = read_word(data, offset + 2);
    if (pal_count > 256 || pal_start + pal_count > 256) {
        throw std::runtime_error("Invalid palette parameters: start=" + std::to_string(pal_start) +
                                 ", count=" + std::to_string(pal_count));
    }
    size_t data_offset = (version == 0) ? 4 : 6;
    size_t expected_bytes = pal_count * 3;
    if (offset + data_offset + expected_bytes > data.size()) {
        throw std::runtime_error("Insufficient palette data: expected " + std::to_string(expected_bytes) +
                                 ", available " + std::to_string(data.size() - offset - data_offset));
    }
    for (uint16_t i = 0; i < pal_count * 3; ++i) {
        palette[pal_start * 3 + i] = data[offset + data_offset + i];
    }
}

void MVEVideoChunkDecoder::handle_opcode_08(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
    if (len < 6) {
        throw std::runtime_error("Invalid audio frame length: " + std::to_string(len));
    }
    uint16_t seq_index = read_word(data, offset);
    uint16_t stream_mask = read_word(data, offset + 2);
    uint16_t stream_len = read_word(data, offset + 4);
    output.audio_frame.is_silence = false;
    output.audio_frame.samples.resize(stream_len * (is_stereo ? 2 : 1));

    if (is_compressed) {
        if (offset + 6 + stream_len > data.size()) {
            throw std::runtime_error("Invalid audio data length: expected " + std::to_string(stream_len) +
                                     ", available " + std::to_string(data.size() - offset - 6));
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
            throw std::runtime_error("Invalid uncompressed audio data length: expected " +
                                     std::to_string(stream_len * 2) + ", available " +
                                     std::to_string(data.size() - offset - 6));
        }
        for (uint16_t i = 0; i < stream_len; ++i) {
            output.audio_frame.samples[i] = read_word(data, offset + 6 + i * 2);
        }
    }
}

void MVEVideoChunkDecoder::handle_opcode_09(const std::vector<uint8_t>& data, size_t offset, uint16_t len, Output& output) {
    if (len < 6) {
        throw std::runtime_error("Invalid silence frame length: " + std::to_string(len));
    }
    uint16_t stream_len = read_word(data, offset + 4);
    output.audio_frame.is_silence = true;
    output.audio_frame.samples.resize(stream_len * (is_stereo ? 2 : 1), 0);
}

void MVEVideoChunkDecoder::handle_opcode_0F(const std::vector<uint8_t>& data, size_t offset, uint16_t len) {
    if (offset + len > data.size()) {
        throw std::runtime_error("Invalid decoding map length: expected " + std::to_string(len) +
                                 ", available " + std::to_string(data.size() - offset));
    }
    decoding_map.assign(data.begin() + offset, data.begin() + offset + len);
}

void MVEVideoChunkDecoder::handle_opcode_11(const std::vector<uint8_t>& data, size_t offset, uint16_t len) {
    size_t map_idx = 0;
    size_t data_idx = offset;
    for (uint16_t y = 0; y < new_frame.height; y += 8) {
        for (uint16_t x = 0; x < new_frame.width; x += 8) {
            if (map_idx >= decoding_map.size() * 2) {
                throw std::runtime_error("Decoding map too short: needed " + std::to_string(map_idx + 1) +
                                         ", available " + std::to_string(decoding_map.size() * 2));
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
            break;
        case 0x2: // Copy from new frame, offset
            if (data_idx >= data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0x2");
            }
            decode_block_02(x, y, data[data_idx++]);
            break;
        case 0x3: // Copy from new frame, negated offset
            if (data_idx >= data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0x3");
            }
            decode_block_03(x, y, data[data_idx++]);
            break;
        case 0x4: // Copy from current frame, symmetric offset
            if (data_idx >= data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0x4");
            }
            decode_block_04(x, y, data[data_idx++]);
            break;
        case 0x5: // Copy from current frame, larger offset
            if (data_idx + 1 >= data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0x5");
            }
            decode_block_05(x, y, data[data_idx], data[data_idx + 1]);
            data_idx += 2;
            break;
        case 0x6: // Skip next two blocks (unsupported)
            std::cerr << "Warning: Unsupported encoding 0x6, skipping" << std::endl;
            return;
        case 0x7: // Patterned block (2 pixels)
            decode_block_07(x, y, data, data_idx);
            break;
        case 0x8: // Patterned block (4 quadrants)
            decode_block_08(x, y, data, data_idx);
            break;
        case 0x9: // Patterned block (4 pixels)
            decode_block_09(x, y, data, data_idx);
            break;
        case 0xA: // Patterned block (4 pixels, quadrants)
            decode_block_0A(x, y, data, data_idx);
            break;
        case 0xB: // Raw 8x8 pixels
            if (data_idx + 64 > data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0xB: expected 64, available " +
                                         std::to_string(data.size() - data_idx));
            }
            copy_raw_block(x, y, data, data_idx, 64, 1, 1);
            data_idx += 64;
            break;
        case 0xC: // Raw 2x2 blocks
            if (data_idx + 16 > data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0xC: expected 16, available " +
                                         std::to_string(data.size() - data_idx));
            }
            copy_raw_block(x, y, data, data_idx, 16, 2, 2);
            data_idx += 16;
            break;
        case 0xD: // Raw 4x4 blocks
            if (data_idx + 4 > data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0xD: expected 4, available " +
                                         std::to_string(data.size() - data_idx));
            }
            copy_raw_block(x, y, data, data_idx, 4, 4, 4);
            data_idx += 4;
            break;
        case 0xE: // Solid block
            if (data_idx >= data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0xE");
            }
            fill_block(x, y, data[data_idx++]);
            break;
        case 0xF: // Dithered block
            if (data_idx + 1 >= data.size()) {
                throw std::runtime_error("Invalid data offset for encoding 0xF");
            }
            fill_dithered_block(x, y, data[data_idx], data[data_idx + 1]);
            data_idx += 2;
            break;
        default:
            throw std::runtime_error("Unsupported encoding 0x" + std::to_string(encoding));
    }
}

void MVEVideoChunkDecoder::decode_block_09(uint16_t x, uint16_t y, const std::vector<uint8_t>& data, size_t& data_idx) {
    if (data_idx + 4 > data.size()) {
        throw std::runtime_error("Invalid data offset for encoding 0x9: expected at least 4 bytes");
    }
    uint8_t p0 = data[data_idx++];
    uint8_t p1 = data[data_idx++];
    uint8_t p2 = data[data_idx++];
    uint8_t p3 = data[data_idx++];

    if (p0 <= p1 && p2 <= p3) {
        // 1x1 pixels, 16 bytes of 2-bit patterns
        if (data_idx + 16 > data.size()) {
            throw std::runtime_error("Invalid data offset for encoding 0x9: expected 16 bytes, available " +
                                     std::to_string(data.size() - data_idx));
        }
        for (uint16_t dy = 0; dy < 8; ++dy) {
            uint16_t bits = read_word(data, data_idx);
            data_idx += 2;
            for (uint16_t dx = 0; dx < 8; ++dx) {
                uint8_t pixel = (bits >> (14 - dx * 2)) & 0x3;
                uint8_t value = (pixel == 0) ? p0 : (pixel == 1) ? p1 : (pixel == 2) ? p2 : p3;
                if (x + dx < new_frame.width && y + dy < new_frame.height) {
                    new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = value;
                }
            }
        }
    } else if (p0 <= p1 && p2 > p3) {
        // 2x2 pixels, 4 bytes of 2-bit patterns
        if (data_idx + 4 > data.size()) {
            throw std::runtime_error("Invalid data offset for encoding 0x9: expected 4 bytes, available " +
                                     std::to_string(data.size() - data_idx));
        }
        for (uint16_t dy = 0; dy < 8; dy += 2) {
            uint8_t bits = data[data_idx++];
            for (uint16_t dx = 0; dx < 8; dx += 2) {
                uint8_t pixel = (bits >> (6 - (dx / 2) * 2)) & 0x3;
                uint8_t value = (pixel == 0) ? p0 : (pixel == 1) ? p1 : (pixel == 2) ? p2 : p3;
                for (uint16_t dy2 = 0; dy2 < 2; ++dy2) {
                    for (uint16_t dx2 = 0; dx2 < 2; ++dx2) {
                        if (x + dx + dx2 < new_frame.width && y + dy + dy2 < new_frame.height) {
                            new_frame.pixels[(y + dy + dy2) * new_frame.width + (x + dx + dx2)] = value;
                        }
                    }
                }
            }
        }
    } else if (p0 > p1 && p2 <= p3) {
        // 2x1 pixels, 8 bytes of 2-bit patterns
        if (data_idx + 8 > data.size()) {
            throw std::runtime_error("Invalid data offset for encoding 0x9: expected 8 bytes, available " +
                                     std::to_string(data.size() - data_idx));
        }
        for (uint16_t dy = 0; dy < 8; ++dy) {
            uint8_t bits = data[data_idx++];
            for (uint16_t dx = 0; dx < 8; dx += 2) {
                uint8_t pixel = (bits >> (6 - (dx / 2) * 2)) & 0x3;
                uint8_t value = (pixel == 0) ? p0 : (pixel == 1) ? p1 : (pixel == 2) ? p2 : p3;
                for (uint16_t dx2 = 0; dx2 < 2; ++dx2) {
                    if (x + dx + dx2 < new_frame.width && y + dy < new_frame.height) {
                        new_frame.pixels[(y + dy) * new_frame.width + (x + dx + dx2)] = value;
                    }
                }
            }
        }
    } else {
        // 1x2 pixels, 8 bytes of 2-bit patterns
        if (data_idx + 8 > data.size()) {
            throw std::runtime_error("Invalid data offset for encoding 0x9: expected 8 bytes, available " +
                                     std::to_string(data.size() - data_idx));
        }
        for (uint16_t dy = 0; dy < 8; dy += 2) {
            uint8_t bits = data[data_idx++];
            for (uint16_t dx = 0; dx < 8; ++dx) {
                uint8_t pixel = (bits >> (14 - dx * 2)) & 0x3;
                uint8_t value = (pixel == 0) ? p0 : (pixel == 1) ? p1 : (pixel == 2) ? p2 : p3;
                for (uint16_t dy2 = 0; dy2 < 2; ++dy2) {
                    if (x + dx < new_frame.width && y + dy + dy2 < new_frame.height) {
                        new_frame.pixels[(y + dy + dy2) * new_frame.width + (x + dx)] = value;
                    }
                }
            }
        }
    }
}

void MVEVideoChunkDecoder::decode_block_0A(uint16_t x, uint16_t y, const std::vector<uint8_t>& data, size_t& data_idx) {
    if (data_idx + 4 > data.size()) {
        throw std::runtime_error("Invalid data offset for encoding 0xA: expected at least 4 bytes");
    }
    uint8_t p0 = data[data_idx++];
    uint8_t p1 = data[data_idx++];
    uint8_t p2 = data[data_idx++];
    uint8_t p3 = data[data_idx++];

    if (p0 <= p1) {
        // Four quadrants, 1x1 pixels
        if (data_idx + 28 > data.size()) {
            throw std::runtime_error("Invalid data offset for encoding 0xA: expected 28 bytes, available " +
                                     std::to_string(data.size() - data_idx));
        }
        std::array<uint8_t, 4> pixels[4] = {
            {p0, p1, p2, p3},
            {data[data_idx], data[data_idx + 4], data[data_idx + 8], data[data_idx + 12]},
            {data[data_idx + 16], data[data_idx + 20], data[data_idx + 24], data[data_idx + 28]},
            {data[data_idx + 32], data[data_idx + 36], data[data_idx + 40], data[data_idx + 44]}
        };
        data_idx += 4;
        for (int quad = 0; quad < 4; ++quad) {
            uint16_t bits[4];
            for (int i = 0; i < 4; ++i) {
                bits[i] = read_word(data, data_idx);
                data_idx += 2;
            }
            uint16_t qx = (quad == 0 || quad == 1) ? 0 : 4;
            uint16_t qy = (quad == 0 || quad == 2) ? 0 : 4;
            for (uint16_t dy = 0; dy < 4; ++dy) {
                for (uint16_t dx = 0; dx < 4; ++dx) {
                    uint8_t pixel = pixels[quad][(bits[dy] >> (14 - dx * 2)) & 0x3];
                    if (x + qx + dx < new_frame.width && y + qy + dy < new_frame.height) {
                        new_frame.pixels[(y + qy + dy) * new_frame.width + (x + qx + dx)] = pixel;
                    }
                }
            }
        }
    } else {
        // Left-right or top-bottom split
        if (data_idx + 16 > data.size()) {
            throw std::runtime_error("Invalid data offset for encoding 0xA: expected 16 bytes, available " +
                                     std::to_string(data.size() - data_idx));
        }
        uint8_t b0 = data[data_idx++], b1 = data[data_idx++], b2 = data[data_idx++], b3 = data[data_idx++];
        uint8_t p4 = data[data_idx++], p5 = data[data_idx++], p6 = data[data_idx++], p7 = data[data_idx++];
        uint8_t b4 = data[data_idx++], b5 = data[data_idx++], b6 = data[data_idx++], b7 = data[data_idx++];
        uint8_t b8 = data[data_idx++], b9 = data[data_idx++], b10 = data[data_idx++], b11 = data[data_idx++];

        if (p4 <= p5) {
            // Left-right split
            for (uint16_t dy = 0; dy < 8; ++dy) {
                for (uint16_t dx = 0; dx < 4; ++dx) {
                    uint8_t pixel = ((b0 + dy % 4) >> (14 - dx * 2)) & 0x3;
                    pixel = (pixel == 0) ? p0 : (pixel == 1) ? p1 : (pixel == 2) ? p2 : p3;
                    if (x + dx < new_frame.width && y + dy < new_frame.height) {
                        new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                    }
                }
                for (uint16_t dx = 4; dx < 8; ++dx) {
                    uint8_t pixel = ((b4 + dy % 4) >> (14 - (dx - 4) * 2)) & 0x3;
                    pixel = (pixel == 0) ? p4 : (pixel == 1) ? p5 : (pixel == 2) ? p6 : p7;
                    if (x + dx < new_frame.width && y + dy < new_frame.height) {
                        new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                    }
                }
            }
        } else {
            // Top-bottom split
            for (uint16_t dy = 0; dy < 4; ++dy) {
                for (uint16_t dx = 0; dx < 8; ++dx) {
                    uint8_t pixel = ((b0 + dy % 4) >> (14 - dx * 2)) & 0x3;
                    pixel = (pixel == 0) ? p0 : (pixel == 1) ? p1 : (pixel == 2) ? p2 : p3;
                    if (x + dx < new_frame.width && y + dy < new_frame.height) {
                        new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                    }
                }
            }
            for (uint16_t dy = 4; dy < 8; ++dy) {
                for (uint16_t dx = 0; dx < 8; ++dx) {
                    uint8_t pixel = ((b4 + dy % 4) >> (14 - dx * 2)) & 0x3;
                    pixel = (pixel == 0) ? p4 : (pixel == 1) ? p5 : (pixel == 2) ? p6 : p7;
                    if (x + dx < new_frame.width && y + dy < new_frame.height) {
                        new_frame.pixels[(y + dy) * new_frame.width + (x + dx)] = pixel;
                    }
                }
            }
        }
    }
}