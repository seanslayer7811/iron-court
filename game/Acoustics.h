// Iron Court - physically based acoustics.
//  - Measured HRTFs (MIT KEMAR dummy head) for true 3D hearing on headphones.
//  - Air: speed of sound and frequency-dependent absorption from temperature and humidity (ISO 9613-1).
//  - Materials: real octave-band absorption and scattering coefficients for every surface.
//  - Room acoustics: each stage's geometry is ray traced (specular + diffuse reflections, scattering
//    off trees/stalls/crowds, open sky) to get its impulse response, which the mixer convolves.
#pragma once
#include "Sim.h"
#include <complex>
#include <cstdint>
#include <string>
#include <vector>

namespace ic {

constexpr int AcBands = 7;                                    // octave bands
constexpr float AcBandHz[AcBands] = { 125, 250, 500, 1000, 2000, 4000, 8000 };

struct Material {
    const char* name;
    float absorb[AcBands];   // fraction of sound energy absorbed per reflection
    float scatter;           // fraction reflected diffusely (rough surfaces, foliage)
};

namespace Mat {
    extern const Material Open, Grass, Dirt, Gravel, Stone, Metal, Wood, Sand, Snow, Mud, Tile, Water,
                          Brick, Rock, Stock, Foliage, Crowd, Facade, Plaster, Fabric;
}
const Material& MaterialFor(Surface s);

struct Air {
    float tempC = 20, humidity = 50;                  // percent relative humidity
    float SpeedOfSound() const;                       // m/s
    float AbsorptionDbPerM(float hz) const;           // ISO 9613-1
    float CutoffForDistance(float metres) const;      // frequency that has lost 3 dB over this distance
};

struct AcousticSpace {
    std::string key;
    float width = 30, depth = 30, height = 12;        // metres; the fight is at the centre of the floor
    const Material* floor = &Mat::Stone;
    const Material* ceiling = &Mat::Open;
    const Material* left = &Mat::Open;
    const Material* right = &Mat::Open;
    const Material* back = &Mat::Open;                // behind the fighters
    const Material* front = &Mat::Open;               // behind the camera
    float clutter = 0;                                // obstacles per volume (trees, stalls, people), 0..1
    const Material* clutterMat = &Mat::Foliage;
    Air air;
};
const AcousticSpace& SpaceFor(const std::string& stageKey);
const std::vector<AcousticSpace>& AllSpaces();

struct RoomIR {
    std::vector<float> l, r;     // reverberant part only, relative to the direct sound at the listener (= 1.0)
    float rt60[AcBands] = {};    // reverberation time per band, seconds
    float earlyToLate = 0;       // C80 clarity, dB
    int raysTraced = 0;
};
RoomIR SimulateRoom(const AcousticSpace& s, int rays = 24000, uint32_t seed = 1);

class Hrtf {
public:
    static constexpr int Taps = 140;          // 128 taps at 44.1 kHz resampled to 48 kHz
    bool Load(const std::string& kemarDir);   // the "diffuse" MIT KEMAR set
    // azimuth: 0 ahead, +90 right, +-180 behind; elevation: -40..90. Interpolates between measured
    // directions and writes Taps coefficients per ear.
    void Get(float azimuthDeg, float elevationDeg, float* left, float* right) const;
    bool loaded = false;
    int count = 0;
private:
    struct Entry { float az; std::vector<float> l, r; };
    struct Ring { float el; std::vector<Entry> e; };
    std::vector<Ring> rings;
};

// Uniform partitioned FFT convolution (long reverbs in real time). Latency = one block.
class Convolver {
public:
    static constexpr int Block = 256;
    void SetIR(const std::vector<float>& ir);
    void Process(const float* in, float* out, int n);   // any n; output delayed by Block samples
    size_t Partitions() const { return parts.size(); }
private:
    using C = std::complex<float>;
    std::vector<std::vector<C>> parts, fdl;
    size_t fdlHead = 0;
    std::vector<float> inBlock, prevBlock, outBlock;
    int fill = 0, outPos = 0;
    std::vector<C> work, acc;
};

void FFT(std::complex<float>* a, int n, bool inverse);

} // namespace ic
