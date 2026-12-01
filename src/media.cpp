#include "media.hpp"
#include <algorithm>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
namespace fs = std::filesystem;
namespace {
SDL_SharedObject *loadRuntime() {
#ifdef _WIN32
    const char *name = "libmlt-7.dll";
#elif defined(__APPLE__)
    const char *name = "libmlt-7.dylib";
#else
    const char *name = "libmlt-7.so.7";
#endif
    fs::path file = name;
    const char *root = SDL_getenv("TOYCUT_MLT_DIR");
    if (!root || !*root)
        root = TOYCUT_DEFAULT_MLT_DIR;
    if (*root) {
        auto dir = fs::absolute(fs::u8path(root));
        file = dir / file;
#ifdef _WIN32
        if (!SetDllDirectoryW(dir.c_str()))
            throw std::runtime_error("Cannot configure the MLT DLL directory");
        auto modules = dir / "lib" / "mlt", data = dir / "share" / "mlt";
        if (fs::is_directory(modules))
            SDL_setenv_unsafe("MLT_REPOSITORY", modules.u8string().c_str(), 0);
        if (fs::is_directory(data))
            SDL_setenv_unsafe("MLT_DATA", data.u8string().c_str(), 0);
#endif
    }
    auto lib = SDL_LoadObject(file.u8string().c_str());
    if (!lib)
        throw std::runtime_error(std::string("Cannot load MLT 7: ") + SDL_GetError());
    return lib;
}
} // namespace
Mlt::Mlt() : library(loadRuntime()) {
    if (!factory_init(SDL_getenv("MLT_REPOSITORY")))
        throw std::runtime_error("MLT initialization failed");
    if (const char *data = SDL_getenv("MLT_DATA"))
        environment_set("MLT_DATA", data);
}
Mlt::~Mlt() {
    factory_close();
    SDL_UnloadObject(library);
}
Owner owned(Handle p, void (*close)(Handle), const char *message) {
    if (!p)
        throw std::runtime_error(message);
    return Owner(p, close);
}
Timeline::Timeline(Mlt &api)
    : m(api), profile(owned(m.profile_init("atsc_720p_25"), m.profile_close, "Missing project profile")),
      graph(nullptr, m.tractor_close) {}
static Owner source(Timeline &t, const fs::path &path) {
    if (!fs::is_regular_file(path))
        throw std::runtime_error("Media file does not exist");
    return owned(t.m.factory_producer(t.profile.get(), "loader", path.u8string().c_str()), t.m.producer_close,
                 "Cannot open media");
}
void Timeline::append(const fs::path &path) {
    auto producer = source(*this, path);
    int length = m.producer_get_playtime(producer.get());
    if (length < 1)
        throw std::runtime_error("Empty media");
    picture.push_back({path, 0, length, {}});
    try {
        rebuild();
    } catch (...) {
        picture.pop_back();
        throw;
    }
}
void Timeline::soundtrack(const fs::path &path) {
    auto old = sound;
    sound = path;
    try {
        rebuild();
    } catch (...) {
        sound = old;
        throw;
    }
}
int Timeline::locate(int pos, int &local) const {
    local = pos;
    for (int i = 0; i < int(picture.size()); ++i) {
        if (local < picture[i].length)
            return i;
        local -= picture[i].length;
    }
    return -1;
}
void Timeline::split(int pos) {
    int local;
    int i = locate(pos, local);
    if (i < 0 || local == 0)
        return;
    auto tail = picture[i];
    tail.first += local;
    tail.length -= local;
    picture.insert(picture.begin() + i + 1, tail);
    picture[i].length = local;
    try {
        rebuild();
    } catch (...) {
        picture[i].length += tail.length;
        picture.erase(picture.begin() + i + 1);
        throw;
    }
}
void Timeline::trim(int pos, bool fromStart) {
    int local;
    int i = locate(pos, local);
    if (i < 0)
        return;
    auto old = picture[i];
    if (fromStart) {
        picture[i].first += local;
        picture[i].length -= local;
    } else
        picture[i].length = local + 1;
    try {
        rebuild();
    } catch (...) {
        picture[i] = std::move(old);
        throw;
    }
}
void Timeline::remove(int pos) {
    int local;
    int i = locate(pos, local);
    if (i < 0)
        return;
    auto old = picture[i];
    picture.erase(picture.begin() + i);
    try {
        rebuild();
    } catch (...) {
        picture.insert(picture.begin() + i, std::move(old));
        throw;
    }
}
void Timeline::rebuild() {
    auto next = owned(m.tractor_new(), m.tractor_close, "Cannot create timeline");
    m.service_set_profile(m.tractor_service(next.get()), profile.get());
    auto list = owned(m.playlist_new(profile.get()), m.playlist_close, "Cannot create picture track");
    int end = 0;
    for (const auto &clip : picture) {
        auto p = source(*this, clip.path);
        if (m.playlist_append_io(list.get(), p.get(), clip.first, clip.first + clip.length - 1))
            throw std::runtime_error("Cannot append clip");
        end += clip.length;
    }
    if (m.tractor_set_track(next.get(), m.playlist_producer(list.get()), 0))
        throw std::runtime_error("Picture track failed");
    if (!sound.empty()) {
        auto p = source(*this, sound);
        m.properties_set_int(m.producer_properties(p.get()), "hide", 1);
        if (m.tractor_set_track(next.get(), p.get(), 1))
            throw std::runtime_error("Audio track failed");
        auto mix =
            owned(m.factory_transition(profile.get(), "mix", nullptr), m.transition_close, "MLT mix missing");
        auto props = m.transition_properties(mix.get());
        m.properties_set_int(props, "always_active", 1);
        m.properties_set_int(props, "sum", 1);
        if (m.field_plant_transition(m.tractor_field(next.get()), mix.get(), 0, 1))
            throw std::runtime_error("Cannot mix tracks");
    }
    graph = std::move(next);
    duration = end;
}
Owner Timeline::frame(int pos) {
    if (!graph || pos < 0 || pos >= duration)
        throw std::runtime_error("Frame outside timeline");
    m.producer_seek(m.tractor_producer(graph.get()), pos);
    Handle f = nullptr;
    m.service_get_frame(m.tractor_service(graph.get()), &f, 0);
    return owned(f, m.frame_close, "Cannot decode frame");
}
