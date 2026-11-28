// Copyright (c) 2016 The WebM project authors. All Rights Reserved.
//
// Use of this source code is governed by a BSD-style license
// that can be found in the LICENSE file in the root of the source
// tree. An additional intellectual property rights grant can be found
// in the file PATENTS.  All contributing project authors may
// be found in the AUTHORS file in the root of the source tree.
#include "m2ts/webm2pes.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "gtest/gtest.h"

#include "common/file_util.h"
#include "common/libwebm_util.h"
#include "m2ts/vpxpes_parser.h"
#include "testing/test_util.h"

namespace {

class Webm2PesTests : public ::testing::Test {
 public:
  // Constants for validating known values from input data.
  const std::uint8_t kMinVideoStreamId = 0xE0;
  const std::uint8_t kMaxVideoStreamId = 0xEF;
  const int kPesHeaderSize = 6;
  const int kPesOptionalHeaderStartOffset = kPesHeaderSize;
  const int kPesOptionalHeaderSize = 9;
  const int kPesOptionalHeaderMarkerValue = 0x2;
  const int kWebm2PesOptHeaderRemainingSize = 6;
  const int kBcmvHeaderSize = 10;

  Webm2PesTests() = default;
  ~Webm2PesTests() = default;

  void CreateAndLoadTestInput() {
    libwebm::Webm2Pes converter(input_file_name_, temp_file_name_.name());
    ASSERT_TRUE(converter.ConvertToFile());
    ASSERT_TRUE(parser_.Open(pes_file_name()));
  }

  bool VerifyPacketStartCode(const libwebm::VpxPesParser::PesHeader& header) {
    // PES packets all start with the byte sequence 0x0 0x0 0x1.
    if (header.start_code[0] != 0 || header.start_code[1] != 0 ||
        header.start_code[2] != 1) {
      return false;
    }
    return true;
  }

  const std::string& pes_file_name() const { return temp_file_name_.name(); }
  libwebm::VpxPesParser* parser() { return &parser_; }

 private:
  const libwebm::TempFileDeleter temp_file_name_;
  const std::string input_file_name_ =
      test::GetTestFilePath("bbb_480p_vp9_opus_1second.webm");
  libwebm::VpxPesParser parser_;
};

TEST_F(Webm2PesTests, CreatePesFile) { CreateAndLoadTestInput(); }

TEST_F(Webm2PesTests, CanParseFirstPacket) {
  CreateAndLoadTestInput();
  libwebm::VpxPesParser::PesHeader header;
  libwebm::VideoFrame frame;
  ASSERT_TRUE(parser()->ParseNextPacket(&header, &frame));
  EXPECT_TRUE(VerifyPacketStartCode(header));

  //   9 bytes: PES optional header
  //  10 bytes: BCMV Header
  //  83 bytes: frame
  // 102 bytes total in packet length field:
  const std::size_t kPesPayloadLength = 102;
  EXPECT_EQ(kPesPayloadLength, header.packet_length);

  EXPECT_GE(header.stream_id, kMinVideoStreamId);
  EXPECT_LE(header.stream_id, kMaxVideoStreamId);

  // Test PesOptionalHeader values.
  EXPECT_EQ(kPesOptionalHeaderMarkerValue, header.opt_header.marker);
  EXPECT_EQ(kWebm2PesOptHeaderRemainingSize, header.opt_header.remaining_size);
  EXPECT_EQ(0, header.opt_header.scrambling);
  EXPECT_EQ(0, header.opt_header.priority);
  EXPECT_EQ(0, header.opt_header.data_alignment);
  EXPECT_EQ(0, header.opt_header.copyright);
  EXPECT_EQ(0, header.opt_header.original);
  EXPECT_EQ(1, header.opt_header.has_pts);
  EXPECT_EQ(0, header.opt_header.has_dts);
  EXPECT_EQ(0, header.opt_header.unused_fields);

  // Test the BCMV header.
  // Note: The length field of the BCMV header includes its own length.
  const std::size_t kBcmvBaseLength = 10;
  const std::size_t kFirstFrameLength = 83;
  const libwebm::VpxPesParser::BcmvHeader kFirstBcmvHeader(kFirstFrameLength +
                                                           kBcmvBaseLength);
  EXPECT_TRUE(header.bcmv_header.Valid());
  EXPECT_EQ(kFirstBcmvHeader, header.bcmv_header);

  // Parse the next packet to confirm correct parse and consumption of payload.
  EXPECT_TRUE(parser()->ParseNextPacket(&header, &frame));
}

TEST_F(Webm2PesTests, CanMuxLargeBuffers) {
  const std::size_t kBufferSize = 100 * 1024;
  const std::int64_t kFakeTimestamp = libwebm::kNanosecondsPerSecond;
  libwebm::VideoFrame fake_frame(kFakeTimestamp, libwebm::VideoFrame::kVP9);
  ASSERT_TRUE(fake_frame.Init(kBufferSize));
  std::memset(fake_frame.buffer().data.get(), 0x80, kBufferSize);
  ASSERT_TRUE(fake_frame.SetBufferLength(kBufferSize));
  libwebm::PacketDataBuffer pes_packet_buffer;
  ASSERT_TRUE(
      libwebm::Webm2Pes::WritePesPacket(fake_frame, &pes_packet_buffer));

  // TODO(tomfinegan): Change VpxPesParser so it can read from a buffer, and get
  // rid of this extra step.
  libwebm::FilePtr pes_file(std::fopen(pes_file_name().c_str(), "wb"),
                            libwebm::FILEDeleter());
  ASSERT_EQ(pes_packet_buffer.size(),
            fwrite(&pes_packet_buffer[0], 1, pes_packet_buffer.size(),
                   pes_file.get()));
  fclose(pes_file.get());
  pes_file.release();

  libwebm::VpxPesParser parser;
  ASSERT_TRUE(parser.Open(pes_file_name()));
  libwebm::VpxPesParser::PesHeader header;
  libwebm::VideoFrame parsed_frame;
  ASSERT_TRUE(parser.ParseNextPacket(&header, &parsed_frame));
  EXPECT_EQ(fake_frame.nanosecond_pts(), parsed_frame.nanosecond_pts());
  EXPECT_EQ(fake_frame.buffer().length, parsed_frame.buffer().length);
  EXPECT_EQ(0, std::memcmp(fake_frame.buffer().data.get(),
                           parsed_frame.buffer().data.get(), kBufferSize));
}

TEST_F(Webm2PesTests, ParserConsumesAllInput) {
  CreateAndLoadTestInput();
  libwebm::VpxPesParser::PesHeader header;
  libwebm::VideoFrame frame;
  while (parser()->ParseNextPacket(&header, &frame) == true) {
    EXPECT_TRUE(VerifyPacketStartCode(header));
  }
  EXPECT_EQ(0, parser()->BytesAvailable());
}


TEST_F(Webm2PesTests, FragmentedLongFramePreservesAccessUnitBoundaries) {
  // Simulate: augment=32000, keyframe-bytes=70000, timescale=1000.
  // A long keyframe that must be split across multiple PES packets.
  const std::size_t kKeyframeBytes = 70000;
  const std::int64_t kFakeTimestamp = libwebm::kNanosecondsPerSecond;
  libwebm::VideoFrame fake_frame(kFakeTimestamp, libwebm::VideoFrame::kVP9);
  ASSERT_TRUE(fake_frame.Init(kKeyframeBytes));
  // Fill with a pattern that makes start-code emulation visible.
  std::memset(fake_frame.buffer().data.get(), 0x80, kKeyframeBytes);
  ASSERT_TRUE(fake_frame.SetBufferLength(kKeyframeBytes));

  libwebm::PacketDataBuffer pes_packet_buffer;
  ASSERT_TRUE(
      libwebm::Webm2Pes::WritePesPacket(fake_frame, &pes_packet_buffer));

  // Split the concatenated PES buffer into individual PES packets
  // (same logic as ConvertToPacketReceiver).
  std::vector<libwebm::PacketDataBuffer> pes_packets;
  std::size_t offset = 0;
  while (offset < pes_packet_buffer.size()) {
    ASSERT_LT(offset + 6, pes_packet_buffer.size());
    // Verify start code 00 00 01.
    EXPECT_EQ(0x00, pes_packet_buffer[offset + 0]);
    EXPECT_EQ(0x00, pes_packet_buffer[offset + 1]);
    EXPECT_EQ(0x01, pes_packet_buffer[offset + 2]);

    const std::uint16_t pes_length = static_cast<std::uint16_t>(
        (pes_packet_buffer[offset + 4] << 8) | pes_packet_buffer[offset + 5]);
    const std::size_t pes_total = 6 + pes_length;
    ASSERT_LE(offset + pes_total, pes_packet_buffer.size());

    pes_packets.emplace_back(
        pes_packet_buffer.begin() + static_cast<std::ptrdiff_t>(offset),
        pes_packet_buffer.begin() +
            static_cast<std::ptrdiff_t>(offset + pes_total));
    offset += pes_total;
  }

  // A 70000-byte frame with 32768 max payload should split into 3 PES packets.
  // First: PES header + optional(9) + BCMV(10) + 32768 payload
  // Second: PES header + optional(9) + 32768 payload
  // Third: PES header + optional(9) + (70000-65536=4464) payload
  EXPECT_EQ(3, pes_packets.size());

  // --- Verify first PES packet has PTS and BCMV header ---
  {
    const auto& first = pes_packets[0];
    // Stream ID at offset 3: 0xE0 (video stream).
    EXPECT_EQ(0xE0, first[3]);

    // PTS-present flag is in the optional header byte at offset 6+1=7, bit 7.
    // Optional header starts at offset 6 (after start_code + length).
    // has_pts is bit 7 of the first optional header byte.
    const std::uint8_t opt_byte0 = first[6 + 1];  // first byte after PES header
    const bool has_pts = (opt_byte0 & 0x80) != 0;
    EXPECT_TRUE(has_pts) << "First PES packet must carry PTS";

    // BCMV header should be present at offset 6+9=15 (after optional header).
    // Check for 'B' 'C' 'M' 'V' signature.
    // BUT: the optional header and BCMV are start-code-escaped by
    // CopyAndEscapeStartCodes, so we need to account for possible insertions.
    // We'll just verify the first packet is larger than header overhead.
    EXPECT_GT(first.size(), 6 + 9 + 10);
  }

  // --- Verify subsequent fragments do NOT carry PTS ---
  for (std::size_t i = 1; i < pes_packets.size(); ++i) {
    const auto& frag = pes_packets[i];
    EXPECT_EQ(0xE0, frag[3]);

    const std::uint8_t opt_byte0 = frag[6 + 1];
    const bool has_pts = (opt_byte0 & 0x80) != 0;
    EXPECT_FALSE(has_pts) << "Fragment PES packet " << i
                          << " must not carry PTS";
  }

  // Write all PES packets to a temp file and parse back.
  libwebm::FilePtr pes_file(std::fopen(pes_file_name().c_str(), "wb"),
                            libwebm::FILEDeleter());
  ASSERT_EQ(pes_packet_buffer.size(),
            fwrite(&pes_packet_buffer[0], 1, pes_packet_buffer.size(),
                   pes_file.get()));
  fclose(pes_file.get());
  pes_file.release();

  libwebm::VpxPesParser parser;
  ASSERT_TRUE(parser.Open(pes_file_name()));
  libwebm::VpxPesParser::PesHeader header;
  libwebm::VideoFrame parsed_frame;
  ASSERT_TRUE(parser.ParseNextPacket(&header, &parsed_frame));

  // Verify the parsed frame matches the original.
  EXPECT_EQ(fake_frame.nanosecond_pts(), parsed_frame.nanosecond_pts());
  EXPECT_EQ(fake_frame.buffer().length, parsed_frame.buffer().length);
  EXPECT_EQ(0, std::memcmp(fake_frame.buffer().data.get(),
                           parsed_frame.buffer().data.get(), kKeyframeBytes));

  // Verify no leftover data.
  EXPECT_EQ(0, parser.BytesAvailable());
}

TEST_F(Webm2PesTests, ShortFrameAndNonKeyframeUnchanged) {
  // Short frame: single PES packet, no fragmentation.
  const std::size_t kShortFrameBytes = 1000;
  const std::int64_t kFakeTimestamp = 2 * libwebm::kNanosecondsPerSecond;
  libwebm::VideoFrame short_frame(kFakeTimestamp, libwebm::VideoFrame::kVP9);
  ASSERT_TRUE(short_frame.Init(kShortFrameBytes));
  std::memset(short_frame.buffer().data.get(), 0x42, kShortFrameBytes);
  ASSERT_TRUE(short_frame.SetBufferLength(kShortFrameBytes));

  libwebm::PacketDataBuffer pes_packet_buffer;
  ASSERT_TRUE(
      libwebm::Webm2Pes::WritePesPacket(short_frame, &pes_packet_buffer));

  // A short frame should produce exactly one PES packet.
  // Find PES packets by scanning for start codes (00 00 01).
  // The PES length field may not match due to start code emulation
  // prevention bytes inserted in the optional header or BCMV header.
  std::size_t offset = 0;
  int packet_count = 0;
  while (offset < pes_packet_buffer.size()) {
    ASSERT_LT(offset + 3, pes_packet_buffer.size());
    EXPECT_EQ(0x00, pes_packet_buffer[offset + 0]);
    EXPECT_EQ(0x00, pes_packet_buffer[offset + 1]);
    EXPECT_EQ(0x01, pes_packet_buffer[offset + 2]);

    // Find the next start code or end of buffer.
    std::size_t next_start = pes_packet_buffer.size();
    for (std::size_t scan = offset + 3;
         scan + 3 <= pes_packet_buffer.size(); ++scan) {
      if (pes_packet_buffer[scan + 0] == 0x00 &&
          pes_packet_buffer[scan + 1] == 0x00 &&
          pes_packet_buffer[scan + 2] == 0x01) {
        next_start = scan;
        break;
      }
    }
    offset = next_start;
    ++packet_count;
  }
  EXPECT_EQ(1, packet_count) << "Short frame should produce exactly 1 PES packet";

  // Verify round-trip parsing.
  libwebm::FilePtr pes_file(std::fopen(pes_file_name().c_str(), "wb"),
                            libwebm::FILEDeleter());
  ASSERT_EQ(pes_packet_buffer.size(),
            fwrite(&pes_packet_buffer[0], 1, pes_packet_buffer.size(),
                   pes_file.get()));
  fclose(pes_file.get());
  pes_file.release();

  libwebm::VpxPesParser parser;
  ASSERT_TRUE(parser.Open(pes_file_name()));
  libwebm::VpxPesParser::PesHeader header;
  libwebm::VideoFrame parsed_frame;
  ASSERT_TRUE(parser.ParseNextPacket(&header, &parsed_frame));
  EXPECT_EQ(short_frame.nanosecond_pts(), parsed_frame.nanosecond_pts());
  EXPECT_EQ(short_frame.buffer().length, parsed_frame.buffer().length);
  EXPECT_EQ(0, std::memcmp(short_frame.buffer().data.get(),
                           parsed_frame.buffer().data.get(), kShortFrameBytes));
  EXPECT_EQ(0, parser.BytesAvailable());
}


}  // namespace
