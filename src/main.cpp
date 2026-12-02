#include "render.hpp"
#include <SDL3/SDL_main.h>
#include <algorithm>
#include <bitgui/overlay_text.hpp>
#include <bitgui/timeline.hpp>
#include <climits>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <optional>

namespace fs = std::filesystem;
using namespace bitgui;
static void check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}

struct Options {
    struct Input {
        Track track;
        fs::path path;
        int start;
    };
    std::vector<Input> media;
    std::vector<fs::path> effects;
    fs::path output;
    int frames = 0;
};
static Options options(int argc, char **argv) {
    Options opts;
    Track sound = Track::Sound;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto value = [&]() {
            if (++i >= argc)
                throw std::runtime_error("Missing value for " + arg);
            return argv[i];
        };
        if (arg == "--audio-track") {
            std::string number = value();
            check(number == "1" || number == "2" || number == "3", "Expected audio track 1, 2, or 3");
            sound = tracks[number[0] - '0'];
        } else if (arg == "--audio")
            opts.media.push_back({sound, fs::u8path(value()), -1});
        else if (arg == "--audio-at" || arg == "--video-at") {
            std::string number = value();
            size_t used = 0;
            int start = std::stoi(number, &used);
            check(start >= 0 && used == number.size(), "Expected a nonnegative start frame");
            opts.media.push_back(
                {arg == "--audio-at" ? sound : Track::Picture, fs::u8path(value()), start});
        } else if (arg == "--effect")
            opts.effects.push_back(fs::u8path(value()));
        else if (arg == "--export")
            opts.output = fs::u8path(value());
        else if (arg == "--frames") {
            opts.frames = std::stoi(value());
            check(opts.frames > 0, "Expected a positive frame limit");
        } else if (arg.rfind("--", 0) == 0)
            throw std::runtime_error("Unknown option " + arg);
        else
            opts.media.push_back({Track::Picture, fs::u8path(arg), -1});
    }
    return opts;
}
static void exportMovie(Timeline &t, Renderer &r, const fs::path &out, int limit,
                        const std::function<void(int, int)> &progress) {
    check(t.duration > 0, "Add a clip first");
    check(!fs::exists(out), "Export already exists");
    fs::path temp = out;
    temp += ".writing";
    check(fs::create_directory(temp), "Another export is using this filename");
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code ec;
            fs::remove(dir / "movie.mp4", ec);
            fs::remove(dir, ec);
        }
    } cleanup{temp};
    auto path = temp / "movie.mp4";
    auto &m = t.m;
    auto c = owned(m.factory_consumer(t.profile.get(), "avformat", path.u8string().c_str()), m.consumer_close,
                   "Missing MLT avformat consumer");
    auto props = m.consumer_properties(c.get());
    m.properties_set(props, "vcodec", "libx264");
    m.properties_set(props, "acodec", "aac");
    m.properties_set(props, "pix_fmt", "yuv420p");
    m.properties_set_int(props, "frequency", 48000);
    m.properties_set_int(props, "channels", 2);
    m.properties_set_int(props, "put_mode", 1);
    m.properties_set_int(props, "real_time", 0);
    check(m.consumer_start(c.get()) == 0, "Encoder could not start");
    struct Stop {
        Mlt &m;
        Handle c;
        ~Stop() { m.consumer_stop(c); }
    } stop{m, c.get()};
    int count = limit ? std::min(t.duration, limit) : t.duration;
    for (int pos = 0; pos < count; ++pos) {
        progress(pos, count);
        check(!m.consumer_is_stopped(c.get()), "Encoder stopped early");
        auto f = t.frame(pos);
        r.process(t, f.get(), pos, true);
        m.properties_set_int(m.frame_properties(f.get()), "_speed", 1);
        m.consumer_put_frame(c.get(), f.release());
    }
    auto end = owned(m.frame_init(nullptr), m.frame_close, "Cannot finish export");
    m.properties_set_int(m.frame_properties(end.get()), "_speed", 0);
    m.consumer_put_frame(c.get(), end.release());
    while (!m.consumer_is_stopped(c.get())) {
        progress(count, count);
        SDL_Delay(10);
    }
    check(!m.properties_get_int(props, "error") && fs::exists(path) && fs::file_size(path) > 0,
          "Encoder failed");
    std::error_code ec;
    fs::create_hard_link(path, out, ec);
    if (ec)
        fs::copy_file(path, out, fs::copy_options::none);
}
struct Audio {
    SDL_AudioStream *stream = nullptr;
    int queuedTo = 0;
    bool playing = false;
    ~Audio() {
        if (stream)
            SDL_DestroyAudioStream(stream);
    }
    void stop() {
        playing = false;
        if (stream) {
            SDL_PauseAudioStreamDevice(stream);
            SDL_ClearAudioStream(stream);
        }
    }
    void start(int pos) {
        stop();
        if (!stream) {
            SDL_AudioSpec spec{SDL_AUDIO_S16, 2, 48000};
            stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
            check(stream != nullptr, SDL_GetError());
        }
        queuedTo = pos;
        playing = true;
    }
    int tick(Timeline &t) {
        constexpr int bytes = 48000 / Fps * 2 * 2;
        while (queuedTo < t.duration && SDL_GetAudioStreamQueued(stream) < bytes * 4) {
            auto f = t.frame(queuedTo);
            int format = 1, hz = 48000, ch = 2, n = 48000 / Fps;
            void *samples = nullptr;
            check(!t.m.frame_get_audio(f.get(), &samples, &format, &hz, &ch, &n) && samples && format == 1 &&
                      ch == 2 && hz == 48000 && n == 48000 / Fps,
                  "MLT could not mix stereo audio");
            check(SDL_PutAudioStreamData(stream, samples, bytes), SDL_GetError());
            ++queuedTo;
        }
        SDL_ResumeAudioStreamDevice(stream);
        int queued = SDL_GetAudioStreamQueued(stream);
        if (queuedTo == t.duration && queued == 0)
            playing = false;
        return std::clamp(queuedTo - (queued + bytes - 1) / bytes, 0, t.duration - 1);
    }
};
static std::string stamp(int n) {
    char s[32];
    std::snprintf(s, sizeof(s), "%02d:%02d.%02d", n / (60 * Fps), n / Fps % 60, n % Fps);
    return s;
}
struct Button {
    int x, y, w, h;
    std::string label;
    std::function<void()> action;
};

static int run(const Options &opts, SDL_Window *win) {
    const fs::path assets = fs::u8path(SDL_GetBasePath()) / "assets";
    Mlt m;
    Timeline timeline(m);
    Renderer renderer;
    for (const auto &input : opts.media)
        timeline.add(input.track, input.path, input.start);
    for (const auto &path : opts.effects) {
        check(!timeline.picture.empty(), "Effects require a picture clip");
        renderer.validate(path);
        timeline.picture.front().effects.push_back({path});
    }
    if (!opts.output.empty()) {
        exportMovie(timeline, renderer, opts.output, opts.frames, [](int, int) { SDL_PumpEvents(); });
        return 0;
    }
    Canvas ui(BdfFont::load(assets / "7x13B.bdf"));
    Audio audio;
    int pos = 0, last = -1, selected = 0, w = 960, h = 660;
    bool running = true, scrub = false;
    Track lane = Track::Picture;
    struct Drag {
        int index, x, offset, target;
        bool moved = false;
    };
    std::optional<Drag> drag;
    std::string status = "Drag clips to align  |  Shift + arrows nudge 1 frame  |  Drag the ruler to seek";
    std::vector<Button> buttons;
    auto current = [&]() -> Clip * {
        int local;
        int idx = timeline.locate(pos, local);
        return idx < 0 || lane != Track::Picture ? nullptr : &timeline.picture[idx];
    };
    auto seek = [&](int p) {
        audio.stop();
        pos = std::clamp(p, 0, std::max(0, timeline.duration - 1));
        last = -1;
        selected = 0;
    };
    auto play = [&]() {
        if (audio.playing)
            audio.stop();
        else if (timeline.duration) {
            if (pos == timeline.duration - 1)
                pos = 0;
            audio.start(pos);
        }
    };
    auto effect = [&](const fs::path &path) {
        if (auto *clip = current()) {
            renderer.validate(path);
            clip->effects.push_back({path});
            selected = int(clip->effects.size()) - 1;
            last = -1;
        }
    };
    auto active = [&]() -> Effect * {
        auto *clip = current();
        if (!clip || clip->effects.empty())
            return nullptr;
        selected = std::clamp(selected, 0, int(clip->effects.size()) - 1);
        return &clip->effects[selected];
    };
    auto split = [&]() {
        audio.stop();
        timeline.split(lane, pos);
        last = -1;
    };
    auto save = [&]() {
        audio.stop();
        if (!timeline.duration)
            return;
        auto first = std::find_if(tracks.begin(), tracks.end(), [&](Track track) { return !timeline.clips(track).empty(); });
        auto input = timeline.clips(*first).front().path;
        auto prefix = input.parent_path() / input.stem();
        fs::path out;
        for (int i = 1;; ++i) {
            out = prefix;
            out += ".toycut-" + std::to_string(i) + ".mp4";
            if (!fs::exists(out))
                break;
        }
        try {
            exportMovie(timeline, renderer, out, 0, [&](int n, int total) {
                SDL_SetWindowTitle(
                    win, ("ToyCut | Export " + std::to_string(n * 100 / total) + "% | Esc cancels").c_str());
                SDL_Event e;
                while (SDL_PollEvent(&e)) {
                    if (e.type == SDL_EVENT_QUIT)
                        running = false;
                    if (!running || (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE))
                        throw std::runtime_error("Export cancelled");
                }
            });
            status = "Exported " + out.u8string();
        } catch (...) {
            SDL_SetWindowTitle(win, "ToyCut");
            last = -1;
            throw;
        }
        SDL_SetWindowTitle(win, "ToyCut");
        last = -1;
    };
    auto text = [&](std::string_view s, int x, int y, int right, Color color = {.85f, .91f, .92f}) {
        drawBdfLine(ui, s, x, right, y, color);
    };
    auto pixel = [&](float x, float y) {
        int lw, lh;
        SDL_GetWindowSize(win, &lw, &lh);
        return std::pair<int, int>{int(x * w / std::max(lw, 1)), h - 1 - int(y * h / std::max(lh, 1))};
    };
    auto timelineScale = [&]() {
        double span = std::min(double(INT_MAX), timeline.duration + std::max(double(Fps), timeline.duration * .20));
        TimelineScale scale(w, int(std::round(span)), TimelineView{0, span});
        // Reserve ToyCut's track-label gutter and right margin.
        scale.right = std::max(0, w - 16);
        scale.left = std::min(86, scale.right);
        return scale;
    };
    constexpr int rowHeight = 28, rowBottom = 44;
    constexpr int rowTop = rowBottom + rowHeight * int(tracks.size());
    constexpr int extraHeight = rowHeight * (int(tracks.size()) - 2);
    auto rowAt = [&](int y) { return tracks[(rowTop - 1 - y) / rowHeight]; };
    auto moveTarget = [&](const TimelineScale &scale, int x) {
        const auto &clip = timeline.clips(lane)[drag->index];
        int wanted = std::max(0, scale.frameAt(x) - drag->offset);
        int target = wanted;
        double distance = scale.positionAt(scale.left + 5) - scale.first;
        for (auto track : tracks) {
            if (track == lane)
                continue;
            for (const auto &other : timeline.clips(track)) {
                for (int edge : {other.start, other.end()})
                    for (int candidate : {edge, edge - clip.length}) {
                        if (candidate < 0)
                            continue;
                        int delta = std::abs(wanted - candidate);
                        if (delta <= distance) {
                            target = candidate;
                            distance = delta;
                        }
                    }
            }
        }
        return timeline.placement(lane, target, clip.length, drag->index);
    };
    while (running) {
        SDL_GetWindowSizeInPixels(win, &w, &h);
        SDL_Event e;
        while (SDL_PollEvent(&e))
            try {
                const auto scale = timelineScale();
                if (e.type == SDL_EVENT_QUIT)
                    running = false;
                if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) {
                    drag.reset();
                    scrub = false;
                    fs::path path = fs::u8path(e.drop.data);
                    audio.stop();
                    auto point = pixel(e.drop.x, e.drop.y);
                    if (path.extension() == ".shader") {
                        lane = Track::Picture;
                        if (point.second >= rowTop - rowHeight && point.second < rowTop && point.first >= scale.left)
                            seek(scale.frameAt(point.first));
                        effect(path);
                    } else {
                        bool onRow = point.second >= rowBottom && point.second < rowTop && point.first >= scale.left;
                        lane = onRow ? rowAt(point.second) : Track::Picture;
                        seek(timeline.add(lane, path, onRow ? scale.frameAt(point.first) : -1));
                    }
                    last = -1;
                }
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                    drag.reset();
                    scrub = false;
                    switch (e.key.key) {
                    case SDLK_SPACE:
                        play();
                        break;
                    case SDLK_LEFT:
                    case SDLK_RIGHT: {
                        int step = e.key.key == SDLK_LEFT ? -1 : 1;
                        if (e.key.mod & SDL_KMOD_SHIFT) {
                            int local;
                            int i = timeline.locate(pos, local, lane);
                            if (i >= 0) {
                                auto &clip = timeline.clips(lane)[i];
                                int start = timeline.placement(lane, clip.start + step, clip.length, i);
                                timeline.move(lane, i, start);
                                seek(start + local);
                            }
                        } else
                            seek(pos + step);
                        break;
                    }
                    case SDLK_HOME:
                        seek(0);
                        break;
                    case SDLK_S:
                        split();
                        break;
                    case SDLK_I:
                    case SDLK_O: {
                        int local;
                        if (timeline.locate(pos, local, lane) < 0)
                            break;
                        bool fromStart = e.key.key == SDLK_I;
                        audio.stop();
                        timeline.trim(lane, pos, fromStart);
                        seek(fromStart ? pos - local : pos);
                        break;
                    }
                    case SDLK_DELETE:
                        audio.stop();
                        timeline.remove(lane, pos);
                        seek(pos);
                        break;
                    case SDLK_E:
                        save();
                        break;
                    case SDLK_F:
                        effect(assets / "Half-Invert.shader");
                        break;
                    case SDLK_B:
                        if (auto *fx = active()) {
                            fx->enabled = !fx->enabled;
                            last = -1;
                        }
                        break;
                    }
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    auto [x, y] = pixel(e.button.x, e.button.y);
                    if (x >= scale.left && y >= 28 && y < rowTop) {
                        if (y >= 44)
                            lane = rowAt(y);
                        int local;
                        int hit = timeline.locate(scale.frameAt(x), local, lane);
                        seek(scale.frameAt(x));
                        if (y >= 44 && hit >= 0)
                            drag = Drag{hit, x, local, timeline.clips(lane)[hit].start};
                        else
                            scrub = true;
                    } else
                        for (auto &b : buttons)
                            if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
                                b.action();
                                break;
                            }
                }
                if (e.type == SDL_EVENT_MOUSE_MOTION && drag) {
                    int x = pixel(e.motion.x, e.motion.y).first;
                    if (std::abs(x - drag->x) >= 3)
                        drag->moved = true;
                    if (drag->moved)
                        drag->target = moveTarget(scale, x);
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_LEFT) {
                    scrub = false;
                    if (drag && drag->moved) {
                        auto dropped = *drag;
                        int target = moveTarget(scale, pixel(e.button.x, e.button.y).first);
                        drag.reset();
                        timeline.move(lane, dropped.index, target);
                        seek(target + dropped.offset);
                    }
                    drag.reset();
                }
                if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                    drag.reset();
                    scrub = false;
                }
                if (scrub && e.type == SDL_EVENT_MOUSE_MOTION)
                    seek(scale.frameAt(pixel(e.motion.x, e.motion.y).first));
            } catch (const std::exception &ex) {
                audio.stop();
                status = ex.what();
            }
        try {
            if (audio.playing)
                pos = audio.tick(timeline);
            if (timeline.duration && pos != last) {
                auto f = timeline.frame(pos);
                renderer.process(timeline, f.get(), pos, false);
                last = pos;
            }
        } catch (const std::exception &ex) {
            audio.stop();
            status = ex.what();
            last = pos;
        }
        glClearColor(.055f, .065f, .075f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        int previewH = std::max(1, h - (200 + extraHeight));
        int pw = std::min(w - 32, previewH * 16 / 9), ph = pw * 9 / 16;
        if (timeline.duration)
            renderer.show((w - pw) / 2, (174 + extraHeight) + (previewH - ph) / 2, pw, ph);
        else
            text("Drop a video here to begin", (w - 182) / 2, h / 2, w);
        glViewport(0, 0, w, h);
        buttons.clear();
        auto button = [&](int x, int y, std::string label, std::function<void()> action) {
            int bw = int(label.size()) * 7 + 16;
            ui.rect(x, y, bw, 23, {.16f, .22f, .24f});
            text(label, x + 8, y + 7, x + bw);
            buttons.push_back({x, y, bw, 23, std::move(label), std::move(action)});
            return x + bw + 5;
        };
        int x = button(12, (134 + extraHeight), audio.playing ? "Pause" : "Play", play);
        x = button(x, (134 + extraHeight), "Split", split);
        x = button(x, (134 + extraHeight), "+ Half invert", [&]() { effect(assets / "Half-Invert.shader"); });
        x = button(x, (134 + extraHeight), "Export MP4", save);
        text(stamp(pos) + " / " + stamp(timeline.duration), x + 6, (141 + extraHeight), w);
        auto *fx = active();
        if (fx) {
            x = button(12, (106 + extraHeight),
                       "FX " + std::to_string(selected + 1) + "/" + std::to_string(current()->effects.size()),
                       [&]() {
                           if (active())
                               selected = (selected + 1) % current()->effects.size();
                       });
            x = button(x, (106 + extraHeight), fx->enabled ? "Bypass" : "Enable", [&]() {
                auto *f = active();
                if (!f)
                    return;
                f->enabled = !f->enabled;
                last = -1;
            });
            x = button(x, (106 + extraHeight), "Mix -", [&]() {
                auto *f = active();
                if (!f)
                    return;
                f->mix = std::max(0.f, f->mix - .1f);
                last = -1;
            });
            x = button(x, (106 + extraHeight), "Mix +", [&]() {
                auto *f = active();
                if (!f)
                    return;
                f->mix = std::min(1.f, f->mix + .1f);
                last = -1;
            });
            x = button(x, (106 + extraHeight), "Earlier", [&]() {
                if (active() && selected > 0) {
                    auto &stack = current()->effects;
                    std::swap(stack[selected], stack[selected - 1]);
                    --selected;
                    last = -1;
                }
            });
            text(fx->path.stem().u8string() + " " + std::to_string(int(fx->mix * 100 + .5)) + "%", x + 4, (113 + extraHeight),
                 w);
        }
        const auto scale = timelineScale();
        for (auto track : tracks) {
            int y = rowTop - (int(track) + 1) * rowHeight;
            std::string label = track == Track::Picture ? "PICTURE" : "SOUND " + std::to_string(int(track));
            text(label, 12, y + 8, scale.left - 1);
            ui.rect(scale.left, y, scale.right - scale.left, 25, {.11f, .14f, .15f});
            const auto &clips = timeline.clips(track);
            for (int i = 0; i < int(clips.size()); ++i) {
                const auto &clip = clips[i];
                int start =
                    (drag && drag->moved && lane == track && i == drag->index) ? drag->target : clip.start;
                int left = scale.x(start), right = std::min(scale.right, scale.x(start + clip.length));
                bool highlight = track == lane && pos >= clip.start && pos < clip.end();
                ui.rect(left, y, std::max(1, right - left - 1), 25,
                        highlight ? Color{.18f, .39f, .39f} : Color{.16f, .26f, .28f});
                text(clip.path.filename().u8string(), left + 4, y + 8, right - 2);
            }
        }
        for (int tick = 0; tick < 5; ++tick) {
            int frame = int(scale.span * tick / 5);
            int x = scale.x(frame);
            ui.rect(x, 30, 1, 10, {.5f, .5f, .5f});
            text(stamp(frame), x + 3, 31, scale.right);
        }
        if (timeline.duration)
            ui.rect(scale.x(pos), 30, 2, rowTop - 30, {1, .74f, .32f});
        if (drag && drag->moved)
            text("Start " + stamp(drag->target) + "  (frame " + std::to_string(drag->target) + ")", 12, 16,
                 w - 12);
        else
            text(renderer.warning.empty() ? status : renderer.warning, 12, 16, w - 12);
        ui.flush(w, h);
        SDL_GL_SwapWindow(win);
        SDL_Delay(audio.playing ? 2 : 12);
    }
    return 0;
}

int main(int argc, char **argv) try {
    auto opts = options(argc, argv);
    check(SDL_Init(SDL_INIT_VIDEO | (opts.output.empty() ? SDL_INIT_AUDIO : 0)), SDL_GetError());
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#ifdef __APPLE__
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
    auto win = SDL_CreateWindow("ToyCut", 960, 660,
                                SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                    (opts.output.empty() ? 0 : SDL_WINDOW_HIDDEN));
    check(win != nullptr, SDL_GetError());
    SDL_SetWindowMinimumSize(win, 640, 420);
    auto ctx = SDL_GL_CreateContext(win);
    check(ctx != nullptr, SDL_GetError());
    int result = run(opts, win);
    SDL_GL_DestroyContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return result;
} catch (const std::exception &ex) {
    std::cerr << "ToyCut: " << ex.what() << "\n";
    return 1;
}
