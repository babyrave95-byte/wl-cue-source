#pragma once
// Det mixern läser ljud från: en fil (AudioSource) eller en direktkälla (NDI). 48 kHz stereo float.
#include <cstdint>

namespace media {

class AudioReader {
public:
    virtual ~AudioReader() = default;
    virtual int read(float* out, int frames) = 0;   // anropas bara av mixern, får aldrig vänta
    virtual bool finished() const = 0;
    virtual uint64_t underruns() const = 0;
};

}
