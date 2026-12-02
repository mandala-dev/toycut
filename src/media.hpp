#pragma once
#include <SDL3/SDL.h>
#include <array>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <vector>

// Opaque functions from the MLT 7 C ABI allow loading a desktop runtime without
// exposing private pthread structures to the application's compiler on Windows.
using Handle = void *;
struct Mlt {
    SDL_SharedObject *library;
    explicit Mlt();
    ~Mlt();

  private:
    template <class T> T symbol(const char *name) {
        auto p = SDL_LoadFunction(library, name);
        if (!p)
            throw std::runtime_error(SDL_GetError());
        return reinterpret_cast<T>(p);
    }

  public:
#define FN(R, N, ...) R (*N)(__VA_ARGS__) = symbol<decltype(N)>("mlt_" #N)
    FN(Handle, factory_init, const char *);
    FN(void, factory_close);
    FN(int, environment_set, const char *, const char *);
    FN(Handle, profile_init, const char *);
    FN(void, profile_close, Handle);
    FN(Handle, factory_producer, Handle, const char *, const void *);
    FN(Handle, producer_service, Handle);
    FN(Handle, producer_properties, Handle);
    FN(int, producer_get_playtime, Handle);
    FN(int, producer_seek, Handle, int);
    FN(void, producer_close, Handle);
    FN(int, service_get_frame, Handle, Handle *, int);
    FN(void, service_set_profile, Handle, Handle);
    FN(Handle, tractor_new);
    FN(Handle, tractor_producer, Handle);
    FN(Handle, tractor_service, Handle);
    FN(Handle, tractor_field, Handle);
    FN(int, tractor_set_track, Handle, Handle, int);
    FN(void, tractor_close, Handle);
    FN(Handle, factory_transition, Handle, const char *, const void *);
    FN(Handle, transition_properties, Handle);
    FN(int, field_plant_transition, Handle, Handle, int, int);
    FN(void, transition_close, Handle);
    FN(Handle, playlist_new, Handle);
    FN(Handle, playlist_producer, Handle);
    FN(int, playlist_append_io, Handle, Handle, int, int);
    FN(int, playlist_blank, Handle, int);
    FN(void, playlist_close, Handle);
    FN(int, frame_get_image, Handle, unsigned char **, int *, int *, int *, int);
    FN(int, frame_get_audio, Handle, void **, int *, int *, int *, int *);
    FN(Handle, frame_properties, Handle);
    FN(Handle, frame_init, Handle);
    FN(void, frame_close, Handle);
    FN(int, properties_set, Handle, const char *, const char *);
    FN(int, properties_set_int, Handle, const char *, int);
    FN(int, properties_get_int, Handle, const char *);
    FN(Handle, factory_consumer, Handle, const char *, const void *);
    FN(Handle, consumer_properties, Handle);
    FN(int, consumer_start, Handle);
    FN(int, consumer_put_frame, Handle, Handle);
    FN(int, consumer_is_stopped, Handle);
    FN(int, consumer_stop, Handle);
    FN(void, consumer_close, Handle);
#undef FN
};
using Owner = std::unique_ptr<void, void (*)(void *)>;
Owner owned(Handle p, void (*close)(Handle), const char *message);
constexpr int Width = 1280, Height = 720, Fps = 25;
struct Effect {
    std::filesystem::path path;
    float mix = 1;
    bool enabled = true;
};
struct Clip {
    std::filesystem::path path;
    int first, length, start;
    int end() const { return start + length; }
    std::vector<Effect> effects;
};
enum class Track { Picture, Sound, Sound2, Sound3 };
constexpr std::array tracks{Track::Picture, Track::Sound, Track::Sound2, Track::Sound3};
struct Timeline {
    Mlt &m;
    Owner profile;
    std::vector<Clip> picture;
    std::array<std::vector<Clip>, tracks.size() - 1> sounds;
    Owner graph;
    int duration = 0;
    explicit Timeline(Mlt &api);
    const std::vector<Clip> &clips(Track track) const { return track == Track::Picture ? picture : sounds.at(int(track) - 1); }
    int add(Track track, const std::filesystem::path &path, int start = -1);
    int placement(Track track, int wanted, int length, int skip = -1) const;
    void move(Track track, int index, int start);
    void split(Track track, int frame);
    void trim(Track track, int pos, bool fromStart);
    void remove(Track track, int pos);
    void apply(Track track, std::vector<Clip> changed);
    void rebuild();
    Owner frame(int pos);
    int locate(int pos, int &local, Track track = Track::Picture) const;
};
