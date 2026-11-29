// Verification: frames=0ms,40ms,20ms; cues=on; close=normal
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>

#include "mkvmuxer.hpp"
#include "mkvparser.hpp"
#include "mkvreader.hpp"
#include "mkvmuxerutil.hpp"

class BufferWriter : public mkvmuxer::IMkvWriter {
 public:
  BufferWriter() : pos_(0) {}
  virtual ~BufferWriter() {}

  virtual mkvmuxer::int32 Write(const void* buf, mkvmuxer::uint32 len) {
    if (pos_ + len > data_.size())
      data_.resize(pos_ + len);
    std::memcpy(&data_[pos_], buf, len);
    pos_ += len;
    return 0;
  }

  virtual mkvmuxer::int64 Position() const {
    return static_cast<mkvmuxer::int64>(pos_);
  }

  virtual mkvmuxer::int32 Position(mkvmuxer::int64 position) {
    if (position >= 0) {
      if (static_cast<size_t>(position) > data_.size())
        return -1;
      pos_ = static_cast<size_t>(position);
      return 0;
    }
    return -1;
  }

  virtual bool Seekable() const { return true; }

  virtual void ElementStartNotify(mkvmuxer::uint64, mkvmuxer::int64) {}

  const mkvmuxer::uint8* data() const { return data_.data(); }
  size_t size() const { return data_.size(); }

 private:
  std::vector<mkvmuxer::uint8> data_;
  size_t pos_;
};

class BufferReader : public mkvparser::IMkvReader {
 public:
  BufferReader(const mkvmuxer::uint8* data, size_t size)
      : data_(data), size_(size) {}
  virtual ~BufferReader() {}

  virtual int Read(long long pos, long len, unsigned char* buf) {
    if (pos < 0 || pos + len > static_cast<long long>(size_))
      return -1;
    std::memcpy(buf, data_ + pos, static_cast<size_t>(len));
    return 0;
  }

  virtual int Length(long long* total, long long* available) {
    if (total)
      *total = static_cast<long long>(size_);
    if (available)
      *available = static_cast<long long>(size_);
    return 0;
  }

 private:
  const mkvmuxer::uint8* data_;
  size_t size_;
};

int main() {
  // --- Write phase ---
  BufferWriter writer;
  mkvmuxer::Segment segment;

  const unsigned long long kTimecodeScale = 1000000;  // ns per tick
  segment.Init(&writer);
  segment.set_mode(mkvmuxer::Segment::kFile);
  segment.OutputCues(true);

  mkvmuxer::SegmentInfo* const info = segment.GetSegmentInfo();
  info->set_timecode_scale(kTimecodeScale);
  info->set_writing_app("verify_out_of_order");

  const uint64_t kVideoTrackNumber =
      segment.AddVideoTrack(640, 480, 0);
  if (kVideoTrackNumber == 0) {
    std::fprintf(stderr, "FAIL: AddVideoTrack returned 0\n");
    return 1;
  }
  std::printf("Video track number: %llu\n",
              static_cast<unsigned long long>(kVideoTrackNumber));

  segment.CuesTrack(kVideoTrackNumber);

  const mkvmuxer::uint8 kFrameData0[] = {0x00, 0x00, 0x00, 0x00};
  const mkvmuxer::uint8 kFrameData1[] = {0x01, 0x01, 0x01, 0x01};
  const mkvmuxer::uint8 kFrameData2[] = {0x02, 0x02, 0x02, 0x02};

  bool ok;
  ok = segment.AddFrame(kFrameData0, 4, kVideoTrackNumber, 0, true);
  std::printf("AddFrame(0ms, key): %s\n", ok ? "OK" : "FAIL");
  if (!ok) { std::fprintf(stderr, "FAIL at AddFrame(0ms)\n"); return 1; }

  ok = segment.AddFrame(kFrameData1, 4, kVideoTrackNumber, 40000000, false);
  std::printf("AddFrame(40ms): %s\n", ok ? "OK" : "FAIL");
  if (!ok) { std::fprintf(stderr, "FAIL at AddFrame(40ms)\n"); return 1; }

  ok = segment.AddFrame(kFrameData2, 4, kVideoTrackNumber, 20000000, false);
  std::printf("AddFrame(20ms): %s\n", ok ? "OK" : "FAIL");
  if (!ok) { std::fprintf(stderr, "FAIL at AddFrame(20ms)\n"); return 1; }

  ok = segment.Finalize();
  std::printf("Finalize: %s\n", ok ? "OK" : "FAIL");
  if (!ok) { std::fprintf(stderr, "FAIL at Finalize\n"); return 1; }

  std::printf("Written %zu bytes\n", writer.size());

  // --- Read phase: use mkvparser ---
  BufferReader reader(writer.data(), writer.size());
  long long total = 0;
  reader.Length(&total, nullptr);
  std::printf("Reading %lld bytes\n", total);

  long long pos = 0;
  mkvparser::EBMLHeader ebmlHeader;
  long long ret = ebmlHeader.Parse(&reader, pos);
  if (ret < 0) {
    std::fprintf(stderr, "FAIL: EBMLHeader::Parse returned %lld\n", ret);
    return 1;
  }

  mkvparser::Segment* pSegment = NULL;
  ret = mkvparser::Segment::CreateInstance(&reader, pos, pSegment);
  if (ret != 0 || !pSegment) {
    std::fprintf(stderr, "FAIL: Segment::CreateInstance returned %lld\n", ret);
    return 1;
  }

  ret = pSegment->Load();
  if (ret < 0) {
    std::fprintf(stderr, "FAIL: Segment::Load returned %lld\n", ret);
    delete pSegment;
    return 1;
  }

  // Check Cues
  const mkvparser::Cues* const pCues = pSegment->GetCues();
  if (!pCues) {
    std::fprintf(stderr, "FAIL: no Cues element\n");
    delete pSegment;
    return 1;
  }

  const mkvparser::Tracks* const pTracks = pSegment->GetTracks();
  if (!pTracks) {
    std::fprintf(stderr, "FAIL: no Tracks element\n");
    delete pSegment;
    return 1;
  }

  // Walk through clusters and collect frame timestamps
  const mkvparser::Cluster* pCluster = pSegment->GetFirst();
  int cluster_idx = 0;
  std::vector<long long> frame_timestamps;

  while (pCluster && !pCluster->EOS()) {
    std::printf("\n--- Cluster %d ---\n", cluster_idx);
    const long long cluster_time = pCluster->GetTime();
    std::printf("Cluster timecode: %lld\n", cluster_time);

    const mkvparser::BlockEntry* pEntry;
    long status = pCluster->GetFirst(pEntry);
    if (status < 0) {
      std::fprintf(stderr, "FAIL: GetFirst returned %ld\n", status);
      delete pSegment;
      return 1;
    }

    int block_idx = 0;
    while (pEntry && !pEntry->EOS()) {
      const mkvparser::Block* const pBlock = pEntry->GetBlock();
      if (pBlock) {
        const long long track_num = pBlock->GetTrackNumber();
        const int frame_count = pBlock->GetFrameCount();
        for (int i = 0; i < frame_count; ++i) {
          const long long ts_ns =
              (cluster_time + pBlock->GetTimeCode(pCluster)) * kTimecodeScale;
          frame_timestamps.push_back(ts_ns);
          std::printf("  Block %d: track=%lld ts=%lld ns (%.3f ms)%s\n",
                      block_idx + 1, track_num,
                      ts_ns, ts_ns / 1000000.0,
                      pBlock->IsKey() ? " [KEY]" : "");
        }
        ++block_idx;
      }
      status = pCluster->GetNext(pEntry, pEntry);
      if (status < 0) {
        std::fprintf(stderr, "FAIL: GetNext returned %ld\n", status);
        delete pSegment;
        return 1;
      }
    }

    pCluster = pSegment->GetNext(pCluster);
    ++cluster_idx;
  }

  // --- Check Cue points ---
  std::printf("\n--- Cue Points ---\n");
  const mkvparser::CuePoint* pCP = pCues->GetFirst();
  const mkvparser::CuePoint* pFirstCP = pCP;
  while (pCP) {
    const long long timecode = pCP->GetTimeCode();
    const long long time_ns = timecode * kTimecodeScale;
    std::printf("Cue: timecode=%lld time=%.3f ms\n",
                timecode, time_ns / 1000000.0);

    const mkvparser::CuePoint::TrackPosition* pTP =
        pCP->Find(pTracks->GetTrackByIndex(0));
    if (pTP) {
      std::printf("  TrackPosition: track=%lld pos=%lld block=%ld\n",
                  static_cast<long long>(pTP->m_track),
                  static_cast<long long>(pTP->m_pos),
                  static_cast<long>(pTP->m_block));
    }
    pCP = pCues->GetNext(pCP);
  }

  // --- Verify ---
  std::printf("\n--- Verification ---\n");

  if (frame_timestamps.size() != 3) {
    std::fprintf(stderr, "FAIL: expected 3 frames, got %zu\n",
                 frame_timestamps.size());
    delete pSegment;
    return 1;
  }

  bool order_ok = true;
  for (size_t i = 0; i < frame_timestamps.size(); ++i) {
    std::printf("Frame %zu: %lld ns (%.3f ms)\n",
                i, frame_timestamps[i],
                frame_timestamps[i] / 1000000.0);
    if (i > 0 && frame_timestamps[i] < frame_timestamps[i - 1]) {
      std::fprintf(stderr, "FAIL: frame order violation at index %zu\n", i);
      order_ok = false;
    }
  }

  if (!order_ok) { delete pSegment; return 1; }

  if (frame_timestamps[0] != 0) {
    std::fprintf(stderr, "FAIL: Frame 0 should be 0 ns, got %lld\n",
                 frame_timestamps[0]);
    delete pSegment; return 1;
  }
  if (frame_timestamps[1] != 20000000) {
    std::fprintf(stderr, "FAIL: Frame 1 should be 20000000 ns, got %lld\n",
                 frame_timestamps[1]);
    delete pSegment; return 1;
  }
  if (frame_timestamps[2] != 40000000) {
    std::fprintf(stderr, "FAIL: Frame 2 should be 40000000 ns, got %lld\n",
                 frame_timestamps[2]);
    delete pSegment; return 1;
  }

  std::printf("PASS: frames are in correct sorted order (0ms, 20ms, 40ms)\n");

  // Verify Cue points to correct block
  if (pFirstCP) {
    const mkvparser::CuePoint::TrackPosition* pTP =
        pFirstCP->Find(pTracks->GetTrackByIndex(0));
    if (pTP) {
      std::printf("Cue block number: %ld\n", static_cast<long>(pTP->m_block));
      if (pTP->m_block != 1) {
        std::fprintf(stderr, "FAIL: Cue block should be 1, got %ld\n",
                     static_cast<long>(pTP->m_block));
        delete pSegment; return 1;
      }
      std::printf("PASS: Cue points to block 1 (correct)\n");

      // Verify: seek to the Cue's cluster position and check block
      const mkvparser::Cluster* pCueCluster =
          pSegment->FindOrPreloadCluster(pTP->m_pos);
      if (pCueCluster) {
        const mkvparser::BlockEntry* pBE;
        long s = pCueCluster->GetEntry(pTP->m_block, pBE);
        if (s == 0 && pBE && !pBE->EOS()) {
          const mkvparser::Block* pB = pBE->GetBlock();
          if (pB) {
            const long long block_time_ns =
                (pCueCluster->GetTime() + pB->GetTimeCode(pCueCluster)) *
                kTimecodeScale;
            std::printf("Cue -> Block timestamp: %.3f ms\n",
                        block_time_ns / 1000000.0);
            if (block_time_ns != 0) {
              std::fprintf(stderr,
                           "FAIL: Cue resolves to %.3f ms, expected 0 ms\n",
                           block_time_ns / 1000000.0);
              delete pSegment; return 1;
            }
            std::printf("PASS: Cue resolves to correct block at 0ms\n");
          }
        } else {
          std::fprintf(stderr, "FAIL: GetEntry returned %ld\n", s);
        }
      } else {
        std::fprintf(stderr, "FAIL: FindOrPreloadCluster returned null\n");
      }
    }
  }

  delete pSegment;

  std::printf("\n=== ALL TESTS PASSED ===\n");
  return 0;
}
