#include "sound_bank.h"

#include <windows.h>

#include <cstring>
#include <filesystem>
#include <fstream>

namespace
{
struct Fixture
{
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() / ("sap-audio-test-" + std::to_string(GetCurrentProcessId()));
    const std::filesystem::path lookup = directory / "BankLkup.dat";
    const std::filesystem::path archive = directory / "GENRL";
    const std::filesystem::path overrideFile = directory / "sample.wav";

    Fixture()
    {
        std::filesystem::create_directory(directory);
    }

    ~Fixture()
    {
        std::error_code error;
        std::filesystem::remove(lookup, error);
        std::filesystem::remove(archive, error);
        std::filesystem::remove(overrideFile, error);
        std::filesystem::remove(directory, error);
    }
};

template <class T>
void Put(std::vector<char>& data, std::size_t offset, T value)
{
    std::memcpy(data.data() + offset, &value, sizeof(value));
}

void Write(const std::filesystem::path& path, const std::vector<char>& data)
{
    std::ofstream file(path, std::ios::binary);
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
}

void WriteWave(const Fixture& fixture, std::uint32_t bytes)
{
    std::vector<char> wave(46);
    std::memcpy(wave.data(), "RIFF", 4);
    Put(wave, 4, bytes + 36);
    std::memcpy(wave.data() + 8, "WAVEfmt ", 8);
    Put(wave, 16, std::uint32_t{16});
    Put(wave, 20, std::uint16_t{1});
    Put(wave, 22, std::uint16_t{1});
    Put(wave, 24, std::uint32_t{22050});
    Put(wave, 28, std::uint32_t{44100});
    Put(wave, 32, std::uint16_t{2});
    Put(wave, 34, std::uint16_t{16});
    std::memcpy(wave.data() + 36, "data", 4);
    Put(wave, 40, bytes);
    wave[44] = 42;
    Write(fixture.overrideFile, wave);
}
} // namespace

int main()
{
    const Fixture fixture;
    std::vector<char> lookup(12);
    Put(lookup, 8, std::uint32_t{2});
    Write(fixture.lookup, lookup);
    std::vector<char> archive(4 + 400 * 12 + 2);
    Put(archive, 0, std::uint16_t{1});
    Put(archive, 12, std::uint16_t{22050});
    archive[archive.size() - 2] = 7;
    Write(fixture.archive, archive);

    std::string error;
    OriginalSoundBank bank;
    const auto load = [&] { return bank.Load(fixture.lookup.string(), fixture.archive.string(), 0, error); };
    const auto apply = [&] { return bank.ApplyWaveOverride(0, fixture.overrideFile.string(), error); };
    if (!load() || bank.PcmBytes() != 2 || bank.Get(0)->pcm[0] != 7)
        return 1;
    WriteWave(fixture, 2);
    if (!apply() || !apply() || bank.PcmBytes() != 4 || bank.Get(0)->pcm[0] != 42)
        return 2;
    WriteWave(fixture, 8 * 1024 * 1024 + 2);
    if (apply() || error != "invalid or oversized override data chunk" || bank.Get(0)->pcm[0] != 42)
        return 3;
    if (!bank.RestoreOriginal(0) || bank.PcmBytes() != 2 || bank.Get(0)->pcm[0] != 7)
        return 4;
    Put(lookup, 8, std::uint32_t{32 * 1024 * 1024 + 2});
    Write(fixture.lookup, lookup);
    if (load() || error != "sound bank exceeds the runtime PCM budget" || bank.PcmBytes() != 0)
        return 5;
}
