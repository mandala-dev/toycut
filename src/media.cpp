#include "media.hpp"
#include <algorithm>
#include <limits>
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
void Timeline::apply(Track track, std::vector<Clip> changed) {
    auto &lane = track == Track::Picture ? picture : sounds.at(int(track) - 1);
    std::sort(changed.begin(), changed.end(), [](const Clip &a, const Clip &b) { return a.start < b.start; });
    lane.swap(changed);
    try {
        rebuild();
    } catch (...) {
        lane.swap(changed);
        throw;
    }
}

int Timeline::placement(Track track, int wanted, int length, int skip) const {
    // Find the closest start in the free intervals, allowing a clip to cross its neighbours.
    const auto &lane = clips(track);
    int left = 0, best = -1;
    auto consider = [&](int right) {
        if (right - left < length)
            return;
        int candidate = std::clamp(wanted, left, right - length);
        if (best < 0 || std::abs(candidate - wanted) < std::abs(best - wanted))
            best = candidate;
    };
    wanted = std::max(0, wanted);
    for (int i = 0; i < int(lane.size()); ++i) {
        if (i == skip)
            continue;
        consider(lane[i].start);
        left = lane[i].end();
    }
    consider(std::numeric_limits<int>::max());
    if (best < 0)
        throw std::runtime_error("No space for clip");
    return best;
}
int Timeline::add(Track track, const fs::path &path, int start) {
    auto producer = source(*this, path);
    int length = m.producer_get_playtime(producer.get());
    if (length < 1)
        throw std::runtime_error("Empty media");
    auto lane = clips(track);
    if (start < 0)
        start = lane.empty() ? 0 : lane.back().end();
    start = placement(track, start, length);
    lane.push_back({path, 0, length, start, {}});
    apply(track, std::move(lane));
    return start;
}
int Timeline::locate(int pos, int &local, Track track) const {
    const auto &lane = clips(track);
    for (int i = 0; i < int(lane.size()); ++i) {
        if (pos >= lane[i].start && pos < lane[i].end()) {
            local = pos - lane[i].start;
            return i;
        }
    }
    local = 0;
    return -1;
}
void Timeline::move(Track track, int index, int start) {
    auto lane = clips(track);
    auto &clip = lane.at(index);
    start = placement(track, start, clip.length, index);
    if (clip.start == start)
        return;
    clip.start = start;
    apply(track, std::move(lane));
}
void Timeline::split(Track track, int pos) {
    int local;
    int i = locate(pos, local, track);
    if (i < 0 || !local)
        return;
    auto lane = clips(track);
    auto tail = lane[i];
    tail.start = pos;
    tail.first += local;
    tail.length -= local;
    lane[i].length = local;
    lane.push_back(tail);
    apply(track, std::move(lane));
}
void Timeline::trim(Track track, int pos, bool fromStart) {
    int local;
    int i = locate(pos, local, track);
    if (i < 0)
        return;
    auto lane = clips(track);
    int removed = fromStart ? local : lane[i].length - local - 1;
    if (fromStart)
        lane[i].first += local;
    lane[i].length -= removed;
    for (size_t j = i + 1; j < lane.size(); ++j)
        lane[j].start -= removed;
    apply(track, std::move(lane));
}
void Timeline::remove(Track track, int pos) {
    int local;
    int i = locate(pos, local, track);
    if (i < 0)
        return;
    auto lane = clips(track);
    for (size_t j = i + 1; j < lane.size(); ++j)
        lane[j].start -= lane[i].length;
    lane.erase(lane.begin() + i);
    apply(track, std::move(lane));
}
void Timeline::rebuild() {
    auto next = owned(m.tractor_new(), m.tractor_close, "Cannot create timeline");
    m.service_set_profile(m.tractor_service(next.get()), profile.get());
    int end = 0;
    for (auto track : tracks)
        if (!clips(track).empty())
            end = std::max(end, clips(track).back().end());
    int index = 0;
    for (auto track : tracks) {
        if (track != Track::Picture && clips(track).empty())
            continue;
        auto list = owned(m.playlist_new(profile.get()), m.playlist_close, "Cannot create track");
        int cursor = 0;
        Owner black(nullptr, m.producer_close);
        auto blankTo = [&](int frame) {
            int gap = frame - cursor;
            if (gap <= 0)
                return;
            int error;
            if (track == Track::Picture) {
                if (!black) {
                    black = owned(m.factory_producer(profile.get(), "loader", "color:black"),
                                  m.producer_close, "Missing MLT color producer");
                    auto props = m.producer_properties(black.get());
                    m.properties_set_int(props, "length", end);
                    m.properties_set_int(props, "out", end - 1);
                }
                error = m.playlist_append_io(list.get(), black.get(), 0, gap - 1);
            } else
                error = m.playlist_blank(list.get(), gap - 1);
            if (error)
                throw std::runtime_error("Cannot insert timeline gap");
        };
        for (const auto &clip : clips(track)) {
            blankTo(clip.start);
            auto producer = source(*this, clip.path);
            if (m.playlist_append_io(list.get(), producer.get(), clip.first, clip.first + clip.length - 1))
                throw std::runtime_error("Cannot append clip");
            cursor = clip.end();
        }
        blankTo(end);
        auto producer = m.playlist_producer(list.get());
        if (track != Track::Picture)
            m.properties_set_int(m.producer_properties(producer), "hide", 1);
        if (m.tractor_set_track(next.get(), producer, index))
            throw std::runtime_error("Cannot attach track");
        if (index++ == 0)
            continue;
        auto mix =
            owned(m.factory_transition(profile.get(), "mix", nullptr), m.transition_close, "MLT mix missing");
        auto props = m.transition_properties(mix.get());
        m.properties_set_int(props, "always_active", 1);
        m.properties_set_int(props, "sum", 1);
        if (m.field_plant_transition(m.tractor_field(next.get()), mix.get(), 0, index - 1))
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
