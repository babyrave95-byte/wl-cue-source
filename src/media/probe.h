#pragma once
// Snabb genomgång av en mediefil: vad den innehåller, utan att börja spela.
#include <cstdint>
#include <string>

namespace media {

enum class FileKind { Unknown, Video, Audio, Image };

struct MediaInfo {
    FileKind kind = FileKind::Unknown;
    std::string codec = "-";
    int width = 0, height = 0, bit_depth = 0;   // måtten som bilden visas i, alltså efter 'turn'
    int turn = 0;                       // kvarts varv medurs som filen säger att bilden ska vridas (mobiler och kameror)
    double fps = 0, duration = 0;       // sekunder, 0 = stillbild
    bool has_alpha = false;
    int audio_tracks = 0;
    int audio_rate = 0, audio_channels = 0;
    bool wlc2 = false;
    std::string error;
};

// WLC2-filer känns igen på sina första 8 byte.
bool is_wlc2_file(const std::string& path);
MediaInfo probe(const std::string& path);
int quarter_turns(const int32_t* matrix);    // FFmpegs vridning som kvarts varv medurs, 0..3
FileKind guess_kind_from_extension(const std::string& path);
// FFmpeg vill ha UTF-8 på alla system. På Windows behöver std::filesystem en u8path.
std::string utf8_filename(const std::string& path);

}
