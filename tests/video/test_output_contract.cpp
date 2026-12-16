// ═══════════════════════════════════════════════════════════════════════════
// tests/video/test_output_contract.cpp
//
// Locks the canonical OutputContract resolution + verification contract:
//   - youtube_overlay_v1 resolves to 1920×1080 / 24fps / h264 / yuv420p
//     with audio policy, and unknown profiles fail loud.
//   - assets::sha256_file hashes a file's bytes with the canonical SHA-256
//     primitive (identical to sha256_string of the same bytes).
//   - verify_output_contract fails structural checks on missing files, and
//     separates `passed` (decodable + geometry) from `copy_eligible`
//     (media contract + SHA-256).
// ═══════════════════════════════════════════════════════════════════════════

#include <doctest/doctest.h>

#include <chronon3d/assets/prepared_asset_manifest.hpp>
#include <chronon3d/media/video/canonical_x264.hpp>
#include <chronon3d/media/video/output_contract.hpp>
#include <chronon3d/media/video/packet_assembler.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
}

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using chronon3d::media::video::OutputContract;
using chronon3d::media::video::resolve_output_contract;
using chronon3d::media::video::verify_output_contract;

std::string temp_path(const char* suffix) {
    static std::atomic<unsigned> counter{0};
    return "/tmp/chronon3d_output_contract_" +
           std::to_string(counter.fetch_add(1)) + "_" + suffix;
}

bool ffmpeg_available() {
    return std::system("ffmpeg -version >/dev/null 2>&1") == 0;
}

std::vector<std::uint64_t> decode_video_hashes(const std::string& path) {
    std::vector<std::uint64_t> hashes;
    AVFormatContext* demux = nullptr;
    if (avformat_open_input(&demux, path.c_str(), nullptr, nullptr) < 0) return hashes;
    if (avformat_find_stream_info(demux, nullptr) < 0) {
        avformat_close_input(&demux);
        return hashes;
    }
    const int index = av_find_best_stream(
        demux, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (index < 0) {
        avformat_close_input(&demux);
        return hashes;
    }
    AVCodecParameters* params = demux->streams[index]->codecpar;
    const AVCodec* codec = avcodec_find_decoder(params->codec_id);
    AVCodecContext* decoder = avcodec_alloc_context3(codec);
    if (!codec || !decoder || avcodec_parameters_to_context(decoder, params) < 0 ||
        avcodec_open2(decoder, codec, nullptr) < 0) {
        avcodec_free_context(&decoder);
        avformat_close_input(&demux);
        return hashes;
    }
    AVFrame* frame = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    if (!frame || !packet) {
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&decoder);
        avformat_close_input(&demux);
        return hashes;
    }
    const auto append_frames = [&] {
        while (avcodec_receive_frame(decoder, frame) >= 0) {
            std::uint64_t hash = 14695981039346656037ULL;
            for (int plane = 0; plane < 3; ++plane) {
                const int height = plane == 0 ? frame->height : frame->height / 2;
                const int width = plane == 0 ? frame->width : frame->width / 2;
                for (int y = 0; y < height; ++y) {
                    const auto* row = frame->data[plane] + y * frame->linesize[plane];
                    for (int x = 0; x < width; ++x) {
                        hash ^= row[x];
                        hash *= 1099511628211ULL;
                    }
                }
            }
            hashes.push_back(hash);
            av_frame_unref(frame);
        }
    };
    while (av_read_frame(demux, packet) >= 0) {
        if (packet->stream_index == index &&
            avcodec_send_packet(decoder, packet) >= 0) append_frames();
        av_packet_unref(packet);
    }
    (void)avcodec_send_packet(decoder, nullptr);
    append_frames();
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&demux);
    return hashes;
}

}  // namespace

TEST_CASE("resolve_output_contract: youtube_overlay_v1 resolves canonically") {
    auto result = resolve_output_contract("youtube_overlay_v1");
    REQUIRE(result);
    const auto& c = result.value();
    CHECK(c.width == 1920);
    CHECK(c.height == 1080);
    CHECK(c.fps.num() == 24);
    CHECK(c.fps.den() == 1);
    CHECK(c.video_codec == "h264");
    CHECK(c.pixel_format == "yuv420p");
    CHECK(c.audio_required);
    CHECK(c.audio_streams == 1);
}

TEST_CASE("MuxSession A/V smoke test keeps streams and timestamps coherent") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }

    const auto artifact = temp_path("av_smoke.mp4");
    AVCodecContext* video_codec = avcodec_alloc_context3(nullptr);
    REQUIRE(video_codec != nullptr);
    video_codec->codec_type = AVMEDIA_TYPE_VIDEO;
    video_codec->codec_id = AV_CODEC_ID_MPEG4;
    video_codec->width = 32;
    video_codec->height = 32;
    video_codec->pix_fmt = AV_PIX_FMT_YUV420P;
    video_codec->time_base = AVRational{1, 10};

    AVCodecParameters* audio_params = avcodec_parameters_alloc();
    REQUIRE(audio_params != nullptr);
    audio_params->codec_type = AVMEDIA_TYPE_AUDIO;
    audio_params->codec_id = AV_CODEC_ID_AAC;
    audio_params->sample_rate = 8000;
#if LIBAVCODEC_VERSION_MAJOR >= 59
    av_channel_layout_default(&audio_params->ch_layout, 1);
#else
    audio_params->channel_layout = AV_CH_LAYOUT_MONO;
#endif
    audio_params->format = AV_SAMPLE_FMT_FLTP;
    audio_params->bit_rate = 64000;

    chronon3d::media::MuxSession mux;
    chronon3d::media::AudioStreamConfig audio{
        .params = audio_params, .time_base = AVRational{1, 8000}};
    std::string reason;
    REQUIRE(mux.open(chronon3d::media::MuxOpenConfig{
        .output_path = artifact,
        .video_codec = video_codec,
        .audio = audio}, reason));
    CHECK(mux.has_audio());

    auto packet = [](int stream, int64_t pts, int duration, int size) {
        auto owned = chronon3d::media::OwnedAVPacket(av_packet_alloc());
        REQUIRE(owned != nullptr);
        REQUIRE(av_new_packet(owned.get(), size) >= 0);
        owned->pts = pts;
        owned->dts = pts;
        owned->duration = duration;
        owned->stream_index = stream;
        return owned;
    };

    for (int64_t pts = 0; pts < 10; ++pts) {
        auto video = packet(0, pts, 1, 4);
        REQUIRE(mux.submit_video({std::move(video), AVRational{1, 10}, pts == 0}));
        auto audio_packet = packet(1, pts * 800, 800, 2);
        REQUIRE(mux.submit_audio({std::move(audio_packet), AVRational{1, 8000}, true}));
    }
    REQUIRE(mux.finalize());

    // The mux digest is OPT-IN (MuxOpenConfig::checksum) and this session did
    // not ask for it, so no digest was produced and nothing was read back.
    // That is the contract of the exporter/container lane: its published
    // artifact digest belongs to the output-contract verification
    // (verify_output_contract -> sha256), which is a mandatory pass over the
    // same file. Paying for a second, unread digest cost a full re-read of
    // every artifact on a seekable container — measured live as
    // full_file_reread_count=1 with final_reread_bytes equal to the whole file.
    const auto hash_metrics = mux.hash_metrics();
    CHECK(hash_metrics.output_write_bytes > 0);
    CHECK(hash_metrics.output_seek_count > 0);
    CHECK(hash_metrics.output_overwrite_bytes > 0);
    CHECK_FALSE(mux.checksum_requested());
    CHECK(mux.output_checksum().empty());
    CHECK_FALSE(mux.checksum_used_reread());
    CHECK(hash_metrics.incremental_hash_invalidations == 0);
    CHECK(hash_metrics.final_reread_bytes == 0);

    AVFormatContext* input = nullptr;
    REQUIRE(avformat_open_input(&input, artifact.c_str(), nullptr, nullptr) >= 0);
    REQUIRE(avformat_find_stream_info(input, nullptr) >= 0);
    REQUIRE(input->nb_streams == 2);
    int video_index = -1;
    int audio_index = -1;
    for (unsigned i = 0; i < input->nb_streams; ++i) {
        if (input->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) video_index = static_cast<int>(i);
        if (input->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) audio_index = static_cast<int>(i);
    }
    REQUIRE(video_index >= 0);
    REQUIRE(audio_index >= 0);
    CHECK(input->streams[video_index]->duration > 0);
    CHECK(input->streams[audio_index]->duration > 0);

    int64_t last_video = AV_NOPTS_VALUE;
    int64_t last_audio = AV_NOPTS_VALUE;
    AVPacket* read_packet = av_packet_alloc();
    REQUIRE(read_packet != nullptr);
    while (av_read_frame(input, read_packet) >= 0) {
        if (read_packet->stream_index == video_index) {
            const bool video_monotonic = last_video == AV_NOPTS_VALUE ||
                read_packet->dts >= last_video;
            CHECK(video_monotonic);
            last_video = read_packet->dts;
        } else if (read_packet->stream_index == audio_index) {
            const bool audio_monotonic = last_audio == AV_NOPTS_VALUE ||
                read_packet->dts >= last_audio;
            CHECK(audio_monotonic);
            last_audio = read_packet->dts;
        }
        av_packet_unref(read_packet);
    }
    av_packet_free(&read_packet);
    avformat_close_input(&input);
    avcodec_free_context(&video_codec);
    avcodec_parameters_free(&audio_params);

    CHECK(last_video >= 0);
    CHECK(last_audio >= 0);
    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

// The opt-in side of the same contract, so the two cannot drift apart: a
// caller that ASKS for the digest gets the digest of the final bytes, and pays
// the documented seek/backpatch reread for them (MP4 patches the mdat size near
// the start of the file after the payload, which an append-only hash cannot
// survive). `assemble_segments` is that caller.
TEST_CASE("MuxSession checksum is opt-in and authoritative when requested") {
    const auto artifact = temp_path("checksum_optin.mp4");
    AVCodecContext* video_codec = avcodec_alloc_context3(nullptr);
    REQUIRE(video_codec != nullptr);
    video_codec->codec_type = AVMEDIA_TYPE_VIDEO;
    video_codec->codec_id = AV_CODEC_ID_MPEG4;
    video_codec->width = 32;
    video_codec->height = 32;
    video_codec->pix_fmt = AV_PIX_FMT_YUV420P;
    video_codec->time_base = AVRational{1, 10};

    chronon3d::media::MuxSession mux;
    std::string reason;
    REQUIRE(mux.open(chronon3d::media::MuxOpenConfig{
        .output_path = artifact,
        .video_codec = video_codec,
        .checksum = true}, reason));

    for (int64_t pts = 0; pts < 10; ++pts) {
        auto owned = chronon3d::media::OwnedAVPacket(av_packet_alloc());
        REQUIRE(owned != nullptr);
        REQUIRE(av_new_packet(owned.get(), 4) >= 0);
        owned->pts = pts;
        owned->dts = pts;
        owned->duration = 1;
        REQUIRE(mux.submit_video(chronon3d::media::EncodedPacket{
            std::move(owned), AVRational{1, 10}, pts == 0}));
    }
    REQUIRE(mux.finalize());

    CHECK(mux.checksum_requested());
    const auto hash_metrics = mux.hash_metrics();
    // The requested digest must be the digest of the bytes on disk: that is the
    // whole point of the fallback, and it is why the caller must justify it.
    const auto expected = chronon3d::assets::sha256_file(artifact);
    REQUIRE(expected.has_value());
    CHECK(mux.output_checksum() == expected->hex());
    CHECK(mux.checksum_used_reread());
    CHECK(hash_metrics.incremental_hash_invalidations == 1);
    CHECK(hash_metrics.final_reread_bytes ==
          static_cast<std::uint64_t>(std::filesystem::file_size(artifact)));

    avcodec_free_context(&video_codec);
    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("MuxOutputSegmentWriter emits independent PTS-zero MP4s from one packet timeline") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }

    const auto source_path = temp_path("segment_source.mp4");
    const auto first_path = temp_path("segment_0.mp4");
    const auto second_path = temp_path("segment_1.mp4");
    const auto make_source =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i testsrc2=s=64x48:r=10 -frames:v 8 "
        "-c:v libx264 -pix_fmt yuv420p -bf 0 -g 4 -keyint_min 4 "
        "-sc_threshold 0 -force_key_frames 0,0.4 " + source_path;
    REQUIRE(std::system(make_source.c_str()) == 0);

    AVFormatContext* input = nullptr;
    REQUIRE(avformat_open_input(&input, source_path.c_str(), nullptr, nullptr) >= 0);
    REQUIRE(avformat_find_stream_info(input, nullptr) >= 0);
    const int video_index = av_find_best_stream(
        input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    REQUIRE(video_index >= 0);
    AVStream* video_stream = input->streams[video_index];
    struct SavedPacket {
        chronon3d::media::OwnedAVPacket packet;
    };
    std::vector<SavedPacket> packets;
    std::int64_t second_key_pts = AV_NOPTS_VALUE;
    std::int64_t end_pts = AV_NOPTS_VALUE;
    AVPacket* packet = av_packet_alloc();
    REQUIRE(packet != nullptr);
    while (av_read_frame(input, packet) >= 0) {
        if (packet->stream_index == video_index) {
            auto saved = chronon3d::media::OwnedAVPacket(av_packet_alloc());
            REQUIRE(saved != nullptr);
            REQUIRE(av_packet_ref(saved.get(), packet) >= 0);
            if ((packet->flags & AV_PKT_FLAG_KEY) != 0 && !packets.empty() &&
                second_key_pts == AV_NOPTS_VALUE) {
                second_key_pts = packet->pts;
            }
            end_pts = packet->pts + std::max<std::int64_t>(packet->duration, 1);
            packets.push_back({std::move(saved)});
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    REQUIRE(packets.size() == 8);
    REQUIRE(packets.front().packet->pts == 0);
    REQUIRE(second_key_pts > 0);
    REQUIRE(end_pts > second_key_pts);

    chronon3d::media::MuxOutputSegmentWriter writer;
    std::string reason;
    REQUIRE(writer.open(video_stream->codecpar, video_stream->time_base,
        {{first_path, 0, second_key_pts, 4},
         {second_path, second_key_pts, end_pts, 4}}, false, reason));
    CHECK(writer.segment_count() == 2);
    for (const auto& saved : packets) {
        REQUIRE(writer.submit_video(*saved.packet, video_stream->time_base));
    }
    REQUIRE(writer.finalize());
    avformat_close_input(&input);

    const auto source_hashes = decode_video_hashes(source_path);
    const auto first_hashes = decode_video_hashes(first_path);
    const auto second_hashes = decode_video_hashes(second_path);
    REQUIRE(source_hashes.size() == 8);
    REQUIRE(first_hashes.size() == 4);
    REQUIRE(second_hashes.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(first_hashes[i] == source_hashes[i]);
        CHECK(second_hashes[i] == source_hashes[i + 4]);
    }

    std::error_code ec;
    std::filesystem::remove(source_path, ec);
    std::filesystem::remove(first_path, ec);
    std::filesystem::remove(second_path, ec);
}

TEST_CASE("MuxOutputSegmentWriter mirror emits the whole-timeline clip alongside the segments") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }

    // P4 batch superjob: one still-open codec produces the per-item segments
    // AND the fused whole-timeline clip (the mirror). The mirror must decode
    // to exactly the source timeline (global PTS), while each segment keeps
    // its PTS-zeroed window — so "batch consumed as one clip" and "one MP4 per
    // item" hold at the same time from a single encode session.
    const auto source_path = temp_path("mirror_source.mp4");
    const auto first_path = temp_path("mirror_segment_0.mp4");
    const auto second_path = temp_path("mirror_segment_1.mp4");
    const auto mirror_path = temp_path("mirror_whole.mp4");
    const auto make_source =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i testsrc2=s=64x48:r=10 -frames:v 8 "
        "-c:v libx264 -pix_fmt yuv420p -bf 0 -g 4 -keyint_min 4 "
        "-sc_threshold 0 -force_key_frames 0,0.4 " + source_path;
    REQUIRE(std::system(make_source.c_str()) == 0);

    AVFormatContext* input = nullptr;
    REQUIRE(avformat_open_input(&input, source_path.c_str(), nullptr, nullptr) >= 0);
    REQUIRE(avformat_find_stream_info(input, nullptr) >= 0);
    const int video_index = av_find_best_stream(
        input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    REQUIRE(video_index >= 0);
    AVStream* video_stream = input->streams[video_index];
    std::vector<chronon3d::media::OwnedAVPacket> packets;
    std::int64_t second_key_pts = AV_NOPTS_VALUE;
    std::int64_t end_pts = AV_NOPTS_VALUE;
    AVPacket* packet = av_packet_alloc();
    REQUIRE(packet != nullptr);
    while (av_read_frame(input, packet) >= 0) {
        if (packet->stream_index == video_index) {
            auto saved = chronon3d::media::OwnedAVPacket(av_packet_alloc());
            REQUIRE(saved != nullptr);
            REQUIRE(av_packet_ref(saved.get(), packet) >= 0);
            if ((packet->flags & AV_PKT_FLAG_KEY) != 0 && !packets.empty() &&
                second_key_pts == AV_NOPTS_VALUE) {
                second_key_pts = packet->pts;
            }
            end_pts = packet->pts + std::max<std::int64_t>(packet->duration, 1);
            packets.push_back(std::move(saved));
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    REQUIRE(packets.size() == 8);
    REQUIRE(second_key_pts > 0);

    // Fail-closed: the mirror shares the output namespace with the segments.
    {
        chronon3d::media::MuxOutputSegmentWriter collision;
        std::string collision_reason;
        CHECK_FALSE(collision.open(
            video_stream->codecpar, video_stream->time_base,
            {{first_path, 0, second_key_pts, 4},
             {second_path, second_key_pts, end_pts, 4}},
            false, collision_reason, first_path));
    }

    chronon3d::media::MuxOutputSegmentWriter writer;
    std::string reason;
    REQUIRE(writer.open(video_stream->codecpar, video_stream->time_base,
        {{first_path, 0, second_key_pts, 4},
         {second_path, second_key_pts, end_pts, 4}}, false, reason, mirror_path));
    for (const auto& saved : packets) {
        REQUIRE(writer.submit_video(*saved, video_stream->time_base));
    }
    REQUIRE(writer.finalize());
    avformat_close_input(&input);

    const auto source_hashes = decode_video_hashes(source_path);
    const auto mirror_hashes = decode_video_hashes(mirror_path);
    const auto first_hashes = decode_video_hashes(first_path);
    const auto second_hashes = decode_video_hashes(second_path);
    REQUIRE(source_hashes.size() == 8);
    REQUIRE(mirror_hashes.size() == 8);
    REQUIRE(first_hashes.size() == 4);
    REQUIRE(second_hashes.size() == 4);
    for (std::size_t i = 0; i < 8; ++i) {
        CHECK(mirror_hashes[i] == source_hashes[i]);
    }
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(first_hashes[i] == source_hashes[i]);
        CHECK(second_hashes[i] == source_hashes[i + 4]);
    }

    std::error_code ec;
    std::filesystem::remove(source_path, ec);
    std::filesystem::remove(first_path, ec);
    std::filesystem::remove(second_path, ec);
    std::filesystem::remove(mirror_path, ec);
}

TEST_CASE("MuxOutputSegmentWriter refuses a non-keyframe segment boundary") {
    const auto first_path = temp_path("bad_segment_0.mp4");
    const auto second_path = temp_path("bad_segment_1.mp4");
    AVCodecContext* video_codec = avcodec_alloc_context3(nullptr);
    REQUIRE(video_codec != nullptr);
    video_codec->codec_type = AVMEDIA_TYPE_VIDEO;
    video_codec->codec_id = AV_CODEC_ID_MPEG4;
    video_codec->width = 32;
    video_codec->height = 32;
    video_codec->pix_fmt = AV_PIX_FMT_YUV420P;
    video_codec->time_base = AVRational{1, 10};
    AVCodecParameters* params = avcodec_parameters_alloc();
    REQUIRE(params != nullptr);
    REQUIRE(avcodec_parameters_from_context(params, video_codec) >= 0);

    chronon3d::media::MuxOutputSegmentWriter writer;
    std::string reason;
    REQUIRE(writer.open(params, video_codec->time_base,
        {{first_path, 0, 2}, {second_path, 2, 4}}, false, reason));
    for (std::int64_t pts = 0; pts < 3; ++pts) {
        auto packet = chronon3d::media::OwnedAVPacket(av_packet_alloc());
        REQUIRE(packet != nullptr);
        REQUIRE(av_new_packet(packet.get(), 4) >= 0);
        packet->pts = pts;
        packet->dts = pts;
        packet->duration = 1;
        if (pts == 0) packet->flags |= AV_PKT_FLAG_KEY;
        const bool submitted = writer.submit_video(*packet, video_codec->time_base);
        if (pts < 2) CHECK(submitted);
        else CHECK_FALSE(submitted);
    }
    CHECK_FALSE(writer.finalize());

    avcodec_parameters_free(&params);
    avcodec_free_context(&video_codec);
    std::error_code ec;
    std::filesystem::remove(first_path, ec);
    std::filesystem::remove(second_path, ec);
}

// The fragmented-mp4 side of the same contract: moof/mdat fragments have no
// start-of-file backpatch, so the append-only hash survives to the last byte —
// the checksum is produced WITHOUT the documented reread, and the bytes are
// final while they are appended (the overlay-artifact streaming upload lane).
TEST_CASE("MuxSession fragmented MP4 writes fragments and skips the checksum reread") {
    const auto artifact = temp_path("fragmented.mp4");
    AVCodecContext* video_codec = avcodec_alloc_context3(nullptr);
    REQUIRE(video_codec != nullptr);
    video_codec->codec_type = AVMEDIA_TYPE_VIDEO;
    video_codec->codec_id = AV_CODEC_ID_MPEG4;
    video_codec->width = 32;
    video_codec->height = 32;
    video_codec->pix_fmt = AV_PIX_FMT_YUV420P;
    video_codec->time_base = AVRational{1, 10};

    chronon3d::media::MuxSession mux;
    std::string reason;
    REQUIRE(mux.open(chronon3d::media::MuxOpenConfig{
        .output_path = artifact,
        .video_codec = video_codec,
        .checksum = true,
        .fragmented_mp4 = true}, reason));

    for (int64_t pts = 0; pts < 10; ++pts) {
        auto owned = chronon3d::media::OwnedAVPacket(av_packet_alloc());
        REQUIRE(owned != nullptr);
        REQUIRE(av_new_packet(owned.get(), 4) >= 0);
        owned->pts = pts;
        owned->dts = pts;
        owned->duration = 1;
        REQUIRE(mux.submit_video(chronon3d::media::EncodedPacket{
            std::move(owned), AVRational{1, 10}, pts == 0}));
    }
    REQUIRE(mux.finalize());

    // The digest is authoritative AND append-only: fragmented output has no
    // mdat-size backpatch, so nothing is invalidated and nothing is re-read.
    const auto expected = chronon3d::assets::sha256_file(artifact);
    REQUIRE(expected.has_value());
    CHECK(mux.output_checksum() == expected->hex());
    CHECK_FALSE(mux.checksum_used_reread());
    const auto hash_metrics = mux.hash_metrics();
    CHECK(hash_metrics.incremental_hash_invalidations == 0);
    CHECK(hash_metrics.final_reread_bytes == 0);

    // The container is really fragmented: ftyp + moof boxes are present.
    std::ifstream in(artifact, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in),
                            std::istreambuf_iterator<char>()};
    CHECK(bytes.find("ftyp") != std::string::npos);
    CHECK(bytes.find("moof") != std::string::npos);

    avcodec_free_context(&video_codec);
    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

// A/B parity gate (TICKET-FMP4-STREAMING): the same encoded packets muxed
// into a classic MP4 and into a fragmented MP4 must decode to the SAME frames.
// The container may differ (moov placement, moof fragments); the decoded
// pixels may not. Frame identity is pinned with the suite's canonical FNV-1a
// display framehash over the raw planes — the same convention as the Vulkan
// parity tests — so a wrong timestamp, dropped packet or reordered frame
// changes the hash sequence.
TEST_CASE("MuxSession A/B: classic and fragmented outputs decode to identical frames") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }

    const auto source = temp_path("ab_source.mp4");
    const auto classic = temp_path("ab_classic.mp4");
    const auto fragmented = temp_path("ab_fragmented.mp4");
    const auto make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i testsrc2=s=64x48:r=10 -frames:v 24 "
        "-c:v libx264 -pix_fmt yuv420p -g 8 " + source;
    REQUIRE(std::system(make.c_str()) == 0);

    // Read the source packets ONCE and submit the same sequence to both muxes.
    AVFormatContext* input = nullptr;
    REQUIRE(avformat_open_input(&input, source.c_str(), nullptr, nullptr) >= 0);
    REQUIRE(avformat_find_stream_info(input, nullptr) >= 0);
    const int vidx = av_find_best_stream(input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    REQUIRE(vidx >= 0);
    AVStream* in_stream = input->streams[vidx];

    struct SavedPacket {
        chronon3d::media::OwnedAVPacket packet;
        bool keyframe{false};
    };
    std::vector<SavedPacket> packets;
    AVPacket* read_packet = av_packet_alloc();
    REQUIRE(read_packet != nullptr);
    while (av_read_frame(input, read_packet) >= 0) {
        if (read_packet->stream_index == vidx) {
            auto owned = chronon3d::media::OwnedAVPacket(av_packet_alloc());
            REQUIRE(owned != nullptr);
            REQUIRE(av_packet_ref(owned.get(), read_packet) >= 0);
            packets.push_back({std::move(owned),
                               (read_packet->flags & AV_PKT_FLAG_KEY) != 0});
        }
        av_packet_unref(read_packet);
    }
    av_packet_free(&read_packet);
    REQUIRE(packets.size() == 24);

    const auto mux_into = [&](const std::string& out, bool fragmented) {
        chronon3d::media::MuxSession mux;
        std::string reason;
        REQUIRE(mux.open(chronon3d::media::MuxOpenConfig{
            .output_path = out,
            .video_params = in_stream->codecpar,
            .video_time_base = in_stream->time_base,
            .checksum = true,
            .fragmented_mp4 = fragmented}, reason));
        for (const auto& saved : packets) {
            auto copy = chronon3d::media::OwnedAVPacket(av_packet_alloc());
            REQUIRE(copy != nullptr);
            REQUIRE(av_packet_ref(copy.get(), saved.packet.get()) >= 0);
            REQUIRE(mux.submit_video(chronon3d::media::EncodedPacket{
                std::move(copy), in_stream->time_base, saved.keyframe}));
        }
        REQUIRE(mux.finalize());
        // Both containers must produce the digest of their own final bytes.
        const auto expected = chronon3d::assets::sha256_file(out);
        REQUIRE(expected.has_value());
        CHECK(mux.output_checksum() == expected->hex());
    };
    mux_into(classic, false);
    mux_into(fragmented, true);
    avformat_close_input(&input);

    // Decode every frame of each output and hash the raw planes (canonical
    // FNV-1a display framehash, same as the Vulkan parity tests).
    const auto decode_hashes = [](const std::string& path) {
        std::vector<std::uint64_t> hashes;
        AVFormatContext* demux = nullptr;
        if (avformat_open_input(&demux, path.c_str(), nullptr, nullptr) < 0) {
            return hashes;
        }
        if (avformat_find_stream_info(demux, nullptr) < 0) {
            avformat_close_input(&demux);
            return hashes;
        }
        const int idx = av_find_best_stream(demux, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (idx < 0) {
            avformat_close_input(&demux);
            return hashes;
        }
        AVCodecParameters* params = demux->streams[idx]->codecpar;
        AVCodecContext* decoder =
            avcodec_alloc_context3(avcodec_find_decoder(params->codec_id));
        if (!decoder || avcodec_parameters_to_context(decoder, params) < 0 ||
            avcodec_open2(decoder, avcodec_find_decoder(params->codec_id),
                          nullptr) < 0) {
            avcodec_free_context(&decoder);
            avformat_close_input(&demux);
            return hashes;
        }
        AVFrame* frame = av_frame_alloc();
        AVPacket* pkt = av_packet_alloc();
        const auto hash_frame = [&](const AVFrame* f) {
            std::uint64_t h = 14695981039346656037ULL;
            for (int plane = 0; plane < 3; ++plane) {
                const int height = plane == 0 ? f->height : f->height / 2;
                const int width = plane == 0 ? f->width : f->width / 2;
                for (int y = 0; y < height; ++y) {
                    const auto* row = f->data[plane] + y * f->linesize[plane];
                    for (int x = 0; x < width; ++x) {
                        h ^= row[x];
                        h *= 1099511628211ULL;
                    }
                }
            }
            return h;
        };
        while (av_read_frame(demux, pkt) >= 0) {
            if (pkt->stream_index == idx && avcodec_send_packet(decoder, pkt) >= 0) {
                while (avcodec_receive_frame(decoder, frame) >= 0) {
                    hashes.push_back(hash_frame(frame));
                    av_frame_unref(frame);
                }
            }
            av_packet_unref(pkt);
        }
        avcodec_send_packet(decoder, nullptr);
        while (avcodec_receive_frame(decoder, frame) >= 0) {
            hashes.push_back(hash_frame(frame));
            av_frame_unref(frame);
        }
        av_packet_free(&pkt);
        av_frame_free(&frame);
        avcodec_free_context(&decoder);
        avformat_close_input(&demux);
        return hashes;
    };

    const auto classic_hashes = decode_hashes(classic);
    const auto fragmented_hashes = decode_hashes(fragmented);
    REQUIRE(classic_hashes.size() == 24);
    REQUIRE(fragmented_hashes.size() == 24);
    for (size_t i = 0; i < classic_hashes.size(); ++i) {
        MESSAGE("frame " << i << " classic=" << classic_hashes[i]
                         << " fragmented=" << fragmented_hashes[i]);
        CHECK(classic_hashes[i] == fragmented_hashes[i]);
    }

    std::error_code ec;
    std::filesystem::remove(source, ec);
    std::filesystem::remove(classic, ec);
    std::filesystem::remove(fragmented, ec);
}

TEST_CASE("resolve_output_contract: unknown profile fails loud") {
    auto result = resolve_output_contract("does_not_exist");
    REQUIRE_FALSE(result);
    CHECK(result.error().find("does_not_exist") != std::string::npos);
}

TEST_CASE("assets::sha256_file matches sha256_string of the same bytes") {
    const std::string payload = "chronon-output-contract-sha256-fixture";
    const auto path = temp_path("hash.bin");
    {
        std::ofstream out(path, std::ios::binary);
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }

    const auto file_digest = chronon3d::assets::sha256_file(path);
    REQUIRE(file_digest.has_value());
    const auto string_digest = chronon3d::assets::sha256_string(payload);
    CHECK(file_digest->hex() == string_digest.hex());
    CHECK(file_digest->hex().size() == 64);

    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST_CASE("assets::sha256_file returns nullopt for a missing file") {
    CHECK_FALSE(chronon3d::assets::sha256_file(
        "/tmp/chronon3d_output_contract_definitely_missing.bin").has_value());
}

TEST_CASE("verify_output_contract fails structural checks on a missing file") {
    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.audio_required = false;
    contract.audio_streams = 0;

    const auto result = verify_output_contract(
        "/tmp/chronon3d_output_contract_missing.mp4", contract);
    REQUIRE_FALSE(result.passed);
    CHECK_FALSE(result.copy_eligible);
    CHECK(result.sha256.empty());  // no digest computed
    CHECK_FALSE(result.ffprobe_ms.has_value());  // nothing ran
    CHECK_FALSE(result.sha256_ms.has_value());   // nothing computed
    CHECK_FALSE(result.probe_facts.has_value());  // nothing observed
}

TEST_CASE("verify_output_contract: full pass sets copy_eligible") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }
    const auto artifact = temp_path("verified.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i color=c=black:s=1920x1080:r=24 "
        "-frames:v 3 -c:v libx264 -pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = false;
    contract.audio_streams = 0;
    contract.frame_count = 3;

    const auto result = verify_output_contract(artifact, contract);
    CHECK(result.passed);
    CHECK(result.copy_eligible);
    CHECK(result.width == 1920);
    CHECK(result.height == 1080);
    CHECK(result.video_codec == "h264");
    CHECK(result.pixel_format == "yuv420p");
    CHECK(result.sha256.size() == 64);
    REQUIRE(result.ffprobe_ms.has_value());
    CHECK(*result.ffprobe_ms > 0.0);  // legacy field: in-process probe ran
    REQUIRE(result.sha256_ms.has_value());
    CHECK(*result.sha256_ms > 0.0);   // digest actually computed

    // Fix 2 (TICKET-OVERLAY-THROUGHPUT, dedup): the probe observation is
    // preserved on the result so a downstream receipt builder reuses it
    // instead of probing the same bytes a second time.
    REQUIRE(result.probe_facts.has_value());
    CHECK(result.probe_facts->format_name.find("mp4") != std::string::npos);
    REQUIRE(result.probe_facts->streams.size() == 1);
    CHECK(result.probe_facts->streams[0].width == 1920);
    CHECK(result.probe_facts->streams[0].height == 1080);
    CHECK(result.probe_facts->streams[0].frame_count == 3);

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("verify_output_contract: pix_fmt mismatch passes but not copy_eligible") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }
    const auto artifact = temp_path("wrong_pixfmt.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i color=c=black:s=1920x1080:r=24 "
        "-frames:v 1 -c:v libx264 -pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    // Expect yuv444p — the artifact is decodable (passed) but violates the
    // media contract, so copy_eligible must stay false.
    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv444p";
    contract.audio_required = false;
    contract.audio_streams = 0;

    const auto result = verify_output_contract(artifact, contract);
    CHECK(result.passed);
    CHECK_FALSE(result.copy_eligible);
    CHECK_FALSE(result.sha256.empty());

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("verify_output_contract: frame loss fails render verification") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }
    const auto artifact = temp_path("truncated_frame_count.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i color=c=black:s=1920x1080:r=24 "
        "-frames:v 3 -c:v libx264 -pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = false;
    contract.audio_streams = 0;
    contract.frame_count = 4;

    const auto result = verify_output_contract(artifact, contract);
    CHECK_FALSE(result.passed);
    CHECK_FALSE(result.copy_eligible);
    CHECK(result.failure.find("frame count mismatch") != std::string::npos);
    CHECK_FALSE(result.sha256.empty());

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("verify_output_contract: in-process facts skip the probe") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }
    const auto artifact = temp_path("fastpath.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i color=c=black:s=1920x1080:r=24 "
        "-frames:v 3 -c:v libx264 -pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = false;
    contract.audio_streams = 0;
    contract.frame_count = 3;

    const auto probe = chronon3d::media::video::probe_media(artifact);
    REQUIRE(probe);
    chronon3d::media::video::OutputContractFacts facts;
    facts.trusted_in_process = true;
    facts.trailer_finalized = true;
    facts.expected_bytes = std::filesystem::file_size(artifact);
    facts.media = probe.value();

    const auto result = verify_output_contract(artifact, contract, facts);
    CHECK(result.passed);
    CHECK(result.copy_eligible);
    CHECK(result.contract_fast_path);
    CHECK_FALSE(result.contract_probe_fallback);
    CHECK(result.probe_source == "in_process_mux");
    CHECK_FALSE(result.ffprobe_ms.has_value());
    REQUIRE(result.sha256_ms.has_value());
    CHECK(result.sha256.size() == 64);
    REQUIRE(result.probe_facts.has_value());
    CHECK(result.probe_facts->format_name == facts.media.format_name);

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("verify_output_contract: in-process frame loss fails the fast path") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }
    const auto artifact = temp_path("fastpath_frame_loss.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i color=c=black:s=1920x1080:r=24 "
        "-frames:v 3 -c:v libx264 -pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = false;
    contract.audio_streams = 0;
    contract.frame_count = 3;

    const auto probe = chronon3d::media::video::probe_media(artifact);
    REQUIRE(probe);
    chronon3d::media::video::OutputContractFacts facts;
    facts.trusted_in_process = true;
    facts.trailer_finalized = true;
    facts.expected_bytes = std::filesystem::file_size(artifact);
    facts.media = probe.value();
    REQUIRE(facts.media.streams.size() == 1);
    facts.media.streams[0].frame_count = 4;

    const auto result = verify_output_contract(artifact, contract, facts);
    CHECK_FALSE(result.passed);
    CHECK_FALSE(result.copy_eligible);
    CHECK(result.contract_fast_path);
    CHECK(result.failure.find("frame count mismatch") != std::string::npos);

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("verify_output_contract: incomplete in-process facts fall back to probe") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }
    const auto artifact = temp_path("fastpath_fallback.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i color=c=black:s=1920x1080:r=24 "
        "-frames:v 3 -c:v libx264 -pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = false;
    contract.audio_streams = 0;
    contract.frame_count = 3;

    chronon3d::media::video::OutputContractFacts facts;
    facts.trusted_in_process = true;
    facts.trailer_finalized = true;
    facts.expected_bytes = std::filesystem::file_size(artifact);
    // No media facts: the verifier must probe rather than pass by omission.

    const auto result = verify_output_contract(artifact, contract, facts);
    CHECK(result.passed);
    CHECK(result.copy_eligible);
    CHECK_FALSE(result.contract_fast_path);
    CHECK(result.contract_probe_fallback);
    CHECK(result.probe_source == "fallback");
    REQUIRE(result.ffprobe_ms.has_value());

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("verify_output_contract: artifact changed after close falls back and fails") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }
    const auto artifact = temp_path("fastpath_truncated.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i color=c=black:s=1920x1080:r=24 "
        "-frames:v 3 -c:v libx264 -pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = false;
    contract.audio_streams = 0;
    contract.frame_count = 3;

    const auto probe = chronon3d::media::video::probe_media(artifact);
    REQUIRE(probe);
    chronon3d::media::video::OutputContractFacts facts;
    facts.trusted_in_process = true;
    facts.trailer_finalized = true;
    facts.expected_bytes = std::filesystem::file_size(artifact);
    facts.media = probe.value();

    std::error_code resize_ec;
    std::filesystem::resize_file(artifact, facts.expected_bytes / 2, resize_ec);
    REQUIRE_FALSE(resize_ec);

    const auto result = verify_output_contract(artifact, contract, facts);
    CHECK(result.contract_probe_fallback);
    CHECK_FALSE(result.contract_fast_path);
    CHECK_FALSE(result.passed);

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("verify_output_contract: audio-required facts without audio fall back") {
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }
    const auto artifact = temp_path("fastpath_audio_missing.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i color=c=black:s=1920x1080:r=24 "
        "-frames:v 3 -c:v libx264 -pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = true;
    contract.audio_streams = 1;
    contract.frame_count = 3;

    const auto probe = chronon3d::media::video::probe_media(artifact);
    REQUIRE(probe);
    chronon3d::media::video::OutputContractFacts facts;
    facts.trusted_in_process = true;
    facts.trailer_finalized = true;
    facts.expected_bytes = std::filesystem::file_size(artifact);
    facts.media = probe.value();

    const auto result = verify_output_contract(artifact, contract, facts);
    CHECK(result.contract_probe_fallback);
    CHECK_FALSE(result.contract_fast_path);
    CHECK(result.passed);
    CHECK_FALSE(result.copy_eligible);
    CHECK(result.failure.find("audio stream mismatch") != std::string::npos);

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}

TEST_CASE("verify_output_contract: real MuxSession facts take the fast path") {
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (codec == nullptr) {
        MESSAGE("Skipping — H.264 encoder unavailable");
        return;
    }

    const auto artifact = temp_path("muxer_fastpath.mp4");
    AVCodecContext* codec_ctx = avcodec_alloc_context3(codec);
    REQUIRE(codec_ctx != nullptr);
    codec_ctx->width = 64;
    codec_ctx->height = 48;
    codec_ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    codec_ctx->time_base = AVRational{1, 24};
    codec_ctx->framerate = AVRational{24, 1};
    codec_ctx->gop_size = 12;
    codec_ctx->max_b_frames = 0;
    codec_ctx->bit_rate = 200000;
    codec_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    REQUIRE(avcodec_open2(codec_ctx, codec, nullptr) >= 0);

    chronon3d::media::MuxSession mux;
    std::string reason;
    REQUIRE(mux.open(chronon3d::media::MuxOpenConfig{
        .output_path = artifact,
        .video_codec = codec_ctx}, reason));

    AVFrame* frame = av_frame_alloc();
    REQUIRE(frame != nullptr);
    frame->format = codec_ctx->pix_fmt;
    frame->width = codec_ctx->width;
    frame->height = codec_ctx->height;
    REQUIRE(av_frame_get_buffer(frame, 0) >= 0);

    AVPacket* packet = av_packet_alloc();
    REQUIRE(packet != nullptr);
    int submitted = 0;
    const auto drain = [&]() {
        while (avcodec_receive_packet(codec_ctx, packet) >= 0) {
            const bool key = (packet->flags & AV_PKT_FLAG_KEY) != 0;
            auto owned = chronon3d::media::OwnedAVPacket(av_packet_alloc());
            REQUIRE(owned != nullptr);
            av_packet_move_ref(owned.get(), packet);
            REQUIRE(mux.submit_video({std::move(owned), codec_ctx->time_base, key}));
            ++submitted;
        }
    };
    for (int i = 0; i < 3; ++i) {
        REQUIRE(av_frame_make_writable(frame) >= 0);
        std::memset(frame->data[0], 16 + i * 16,
                    static_cast<std::size_t>(frame->linesize[0]) *
                        static_cast<std::size_t>(frame->height));
        for (int y = 0; y < frame->height / 2; ++y) {
            std::memset(frame->data[1] + y * frame->linesize[1], 128,
                        static_cast<std::size_t>(frame->width / 2));
            std::memset(frame->data[2] + y * frame->linesize[2], 128,
                        static_cast<std::size_t>(frame->width / 2));
        }
        frame->pts = i;
        REQUIRE(avcodec_send_frame(codec_ctx, frame) >= 0);
        drain();
    }
    REQUIRE(avcodec_send_frame(codec_ctx, nullptr) >= 0);
    drain();
    REQUIRE(submitted >= 3);
    REQUIRE(mux.finalize());

    REQUIRE(mux.finalized());
    auto mux_facts = mux.observed_media_facts();
    const auto probed = chronon3d::media::video::probe_media(artifact);
    REQUIRE(probed);
    CHECK(mux_facts.format_name == probed.value().format_name);
    REQUIRE(mux_facts.streams.size() == 1);
    REQUIRE(probed.value().streams.size() == 1);
    auto& mux_video = mux_facts.streams[0];
    const auto& probe_video = probed.value().streams[0];
    CHECK(mux_video.kind == chronon3d::media::video::MediaStreamKind::Video);
    CHECK(probe_video.kind == chronon3d::media::video::MediaStreamKind::Video);
    CHECK(mux_video.codec == probe_video.codec);
    CHECK(mux_video.width == probe_video.width);
    CHECK(mux_video.height == probe_video.height);
    CHECK(mux_video.pixel_format == probe_video.pixel_format);
    const auto fps_of = [](const chronon3d::Rational& rate) {
        return rate.denominator > 0
            ? static_cast<double>(rate.numerator) / rate.denominator : 0.0;
    };
    CHECK(fps_of(mux_video.frame_rate) ==
          doctest::Approx(fps_of(probe_video.frame_rate)));
    if (codec_ctx->extradata != nullptr && codec_ctx->extradata_size > 0) {
        const auto encoder_hash =
            chronon3d::media::video::canonical_x264_sha256_hex(
                codec_ctx->extradata,
                static_cast<std::size_t>(codec_ctx->extradata_size));
        MESSAGE("encoder extradata hash=" << encoder_hash);
        MESSAGE("mux extradata hash=" << mux_video.codec_config_sha256);
        MESSAGE("probe extradata hash=" << probe_video.codec_config_sha256);
    }
    CHECK_FALSE(mux_video.codec_config_sha256.empty());
    // MuxSession::observed_media_facts() reads the extradata after finalize,
    // i.e. the avcC the MP4 muxer actually wrote; the independent probe must
    // observe the same bytes.
    CHECK(mux_video.codec_config_sha256 == probe_video.codec_config_sha256);
    REQUIRE(mux_video.duration.has_value());
    REQUIRE(probe_video.duration.has_value());
    CHECK(mux_video.duration->seconds() ==
          doctest::Approx(probe_video.duration->seconds()));

    // The muxer cannot know the encoder's presentation count; the encoder
    // overrides it. Everything else must already match the canonical probe.
    mux_video.frame_count = 3;
    const auto metrics = mux.hash_metrics();
    REQUIRE(metrics.output_write_bytes >= metrics.output_overwrite_bytes);

    chronon3d::media::video::OutputContractFacts facts;
    facts.trusted_in_process = true;
    facts.trailer_finalized = true;
    facts.expected_bytes =
        metrics.output_write_bytes - metrics.output_overwrite_bytes;
    facts.media = mux_facts;

    OutputContract contract;
    contract.width = 64;
    contract.height = 48;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = false;
    contract.audio_streams = 0;
    contract.frame_count = 3;

    const auto verification = verify_output_contract(artifact, contract, facts);
    CHECK(verification.passed);
    CHECK(verification.copy_eligible);
    CHECK(verification.contract_fast_path);
    CHECK_FALSE(verification.contract_probe_fallback);
    CHECK_FALSE(verification.ffprobe_ms.has_value());

    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&codec_ctx);
    std::error_code remove_ec;
    std::filesystem::remove(artifact, remove_ec);
}

TEST_CASE("verify_output_contract: runtime fast path benchmark") {
    if (std::getenv("CHRONON_BENCH_OUTPUT_CONTRACT") == nullptr) {
        MESSAGE("Skipping — set CHRONON_BENCH_OUTPUT_CONTRACT=1 to run");
        return;
    }
    if (!ffmpeg_available()) {
        MESSAGE("Skipping — ffmpeg CLI required");
        return;
    }

    const auto artifact = temp_path("bench_fastpath.mp4");
    const std::string make =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i testsrc2=s=1920x1080:r=24 "
        "-frames:v 48 -c:v libx264 -preset ultrafast -crf 28 "
        "-pix_fmt yuv420p " + artifact;
    REQUIRE(std::system(make.c_str()) == 0);

    OutputContract contract;
    contract.width = 1920;
    contract.height = 1080;
    contract.fps = chronon3d::FrameRate{24, 1};
    contract.video_codec = "h264";
    contract.pixel_format = "yuv420p";
    contract.audio_required = false;
    contract.audio_streams = 0;
    contract.frame_count = 48;

    // One setup probe builds the fact shape; it is deliberately OUTSIDE the
    // timed region. The production facts come from the finalized MuxSession
    // (covered by the real-mux test above).
    const auto probe = chronon3d::media::video::probe_media(artifact);
    REQUIRE(probe);
    chronon3d::media::video::OutputContractFacts facts;
    facts.trusted_in_process = true;
    facts.trailer_finalized = true;
    facts.expected_bytes = std::filesystem::file_size(artifact);
    facts.media = probe.value();
    for (auto& stream : facts.media.streams) {
        if (stream.kind == chronon3d::media::video::MediaStreamKind::Video) {
            // File-only field; the fast path leaves it unset.
            stream.codec_config_sha256.clear();
            break;
        }
    }

    const auto run = [&](bool fast) {
        const auto start = std::chrono::steady_clock::now();
        const auto result = fast
            ? verify_output_contract(artifact, contract, facts)
            : verify_output_contract(artifact, contract);
        const auto elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        REQUIRE(result.passed);
        CHECK(result.contract_fast_path == fast);
        return elapsed;
    };

    for (int i = 0; i < 2; ++i) {
        (void)run(false);
        (void)run(true);
    }

    std::vector<double> probe_ms;
    std::vector<double> fast_ms;
    probe_ms.reserve(9);
    fast_ms.reserve(9);
    for (int i = 0; i < 9; ++i) {
        probe_ms.push_back(run(false));
        fast_ms.push_back(run(true));
    }

    const auto median = [](std::vector<double> values) {
        std::sort(values.begin(), values.end());
        return values[values.size() / 2];
    };
    const auto probe_p50 = median(probe_ms);
    const auto fast_p50 = median(fast_ms);
    const auto probe_min = *std::min_element(probe_ms.begin(), probe_ms.end());
    const auto fast_min = *std::min_element(fast_ms.begin(), fast_ms.end());
    const auto bytes = std::filesystem::file_size(artifact);

    MESSAGE("BENCH frames=48 bytes=" << bytes
            << " probe_p50_ms=" << probe_p50
            << " fast_p50_ms=" << fast_p50
            << " speedup_x=" << (probe_p50 / fast_p50)
            << " probe_min_ms=" << probe_min
            << " fast_min_ms=" << fast_min);
    CHECK(fast_p50 < probe_p50);

    std::error_code ec;
    std::filesystem::remove(artifact, ec);
}
