#include "render.hpp"
#include <SDL3/SDL_main.h>
#include <algorithm>
#include <bitgui/overlay_text.hpp>
#include <cstdio>
#include <functional>
#include <iostream>

namespace fs = std::filesystem;
using namespace bitgui;
static void check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}

struct Options {
    std::vector<fs::path> media, effects;
    fs::path audio, output;
    int frames = 0;
};
static Options options(int argc, char **argv) {
    Options opts;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto value = [&]() {
            if (++i >= argc)
                throw std::runtime_error("Missing value for " + arg);
            return argv[i];
        };
        if (arg == "--audio")
            opts.audio = fs::u8path(value());
        else if (arg == "--effect")
            opts.effects.push_back(fs::u8path(value()));
        else if (arg == "--export")
            opts.output = fs::u8path(value());
        else if (arg == "--frames") {
            opts.frames = std::stoi(value());
            check(opts.frames > 0, "Expected a positive frame limit");
        } else if (arg.rfind("--", 0) == 0)
            throw std::runtime_error("Unknown option " + arg);
        else
            opts.media.push_back(fs::u8path(arg));
    }
    return opts;
}
static void exportMovie(Timeline &t, Renderer &r, const fs::path &out, int limit,
                        const std::function<void(int, int)> &progress) {
    check(t.duration > 0, "Add a picture clip first");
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
    for (const auto &path : opts.media)
        timeline.append(path);
    if (!opts.audio.empty())
        timeline.soundtrack(opts.audio);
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
    std::string status = "Drop video to append  |  Drop audio on SOUND  |  Drop .shadertoy on a clip";
    std::vector<Button> buttons;
    auto current = [&]() -> Clip * {
        int local;
        int idx = timeline.locate(pos, local);
        return idx < 0 ? nullptr : &timeline.picture[idx];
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
        timeline.split(pos);
        last = -1;
    };
    auto save = [&]() {
        audio.stop();
        if (timeline.picture.empty())
            return;
        auto input = timeline.picture.front().path;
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
    auto timelineSeek = [&](int x) {
        seek(int(std::clamp(double(x - 86) / std::max(1, w - 102), 0., 1.) * timeline.duration));
    };
    while (running) {
        SDL_GetWindowSizeInPixels(win, &w, &h);
        SDL_Event e;
        while (SDL_PollEvent(&e))
            try {
                if (e.type == SDL_EVENT_QUIT)
                    running = false;
                if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) {
                    fs::path path = fs::u8path(e.drop.data);
                    audio.stop();
                    auto point = pixel(e.drop.x, e.drop.y);
                    if (path.extension() == ".shadertoy") {
                        if (point.second >= 70 && point.second < 103 && point.first >= 86)
                            timelineSeek(point.first);
                        effect(path);
                    } else if (point.second >= 44 && point.second < 70)
                        timeline.soundtrack(path);
                    else {
                        int start = timeline.duration;
                        timeline.append(path);
                        seek(start);
                    }
                    last = -1;
                }
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                    switch (e.key.key) {
                    case SDLK_SPACE:
                        play();
                        break;
                    case SDLK_LEFT:
                        seek(pos - 1);
                        break;
                    case SDLK_RIGHT:
                        seek(pos + 1);
                        break;
                    case SDLK_HOME:
                        seek(0);
                        break;
                    case SDLK_S:
                        split();
                        break;
                    case SDLK_I:
                    case SDLK_O: {
                        int local;
                        if (timeline.locate(pos, local) < 0)
                            break;
                        bool fromStart = e.key.key == SDLK_I;
                        audio.stop();
                        timeline.trim(pos, fromStart);
                        seek(fromStart ? pos - local : pos);
                        break;
                    }
                    case SDLK_DELETE:
                        audio.stop();
                        timeline.remove(pos);
                        seek(pos);
                        break;
                    case SDLK_E:
                        save();
                        break;
                    case SDLK_F:
                        effect(assets / "Half-Invert.shadertoy");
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
                    if (x >= 86 && y >= 70 && y < 103) {
                        scrub = true;
                        timelineSeek(x);
                    } else
                        for (auto &b : buttons)
                            if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
                                b.action();
                                break;
                            }
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_UP)
                    scrub = false;
                if (scrub && e.type == SDL_EVENT_MOUSE_MOTION)
                    timelineSeek(pixel(e.motion.x, e.motion.y).first);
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
        int previewH = std::max(1, h - 200);
        int pw = std::min(w - 32, previewH * 16 / 9), ph = pw * 9 / 16;
        if (timeline.duration)
            renderer.show((w - pw) / 2, 174 + (previewH - ph) / 2, pw, ph);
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
        int x = button(12, 134, audio.playing ? "Pause" : "Play", play);
        x = button(x, 134, "Split", split);
        x = button(x, 134, "+ Half invert", [&]() { effect(assets / "Half-Invert.shadertoy"); });
        x = button(x, 134, "Export MP4", save);
        text(stamp(pos) + " / " + stamp(timeline.duration), x + 6, 141, w);
        auto *fx = active();
        if (fx) {
            x = button(12, 106,
                       "FX " + std::to_string(selected + 1) + "/" + std::to_string(current()->effects.size()),
                       [&]() {
                           if (active())
                               selected = (selected + 1) % current()->effects.size();
                       });
            x = button(x, 106, fx->enabled ? "Bypass" : "Enable", [&]() {
                auto *f = active();
                if (!f)
                    return;
                f->enabled = !f->enabled;
                last = -1;
            });
            x = button(x, 106, "Mix -", [&]() {
                auto *f = active();
                if (!f)
                    return;
                f->mix = std::max(0.f, f->mix - .1f);
                last = -1;
            });
            x = button(x, 106, "Mix +", [&]() {
                auto *f = active();
                if (!f)
                    return;
                f->mix = std::min(1.f, f->mix + .1f);
                last = -1;
            });
            x = button(x, 106, "Earlier", [&]() {
                if (active() && selected > 0) {
                    auto &stack = current()->effects;
                    std::swap(stack[selected], stack[selected - 1]);
                    --selected;
                    last = -1;
                }
            });
            text(fx->path.stem().u8string() + " " + std::to_string(int(fx->mix * 100 + .5)) + "%", x + 4, 113,
                 w);
        }
        text("PICTURE", 12, 80, 85);
        text("SOUND", 12, 52, 85);
        int span = std::max(1, w - 102), total = std::max(1, timeline.duration);
        ui.rect(86, 72, span, 27, {.11f, .14f, .15f});
        int start = 0;
        for (const auto &clip : timeline.picture) {
            int left = 86 + int(double(start) * span / total);
            start += clip.length;
            int right = 86 + int(double(start) * span / total);
            ui.rect(left, 72, std::max(1, right - left - 1), 27,
                    &clip == current() ? Color{.18f, .39f, .39f} : Color{.16f, .26f, .28f});
            text(clip.path.filename().u8string(), left + 4, 81, right - 2);
        }
        ui.rect(86, 44, span, 24, {.15f, .19f, .22f});
        text(timeline.sound.empty() ? "Drop soundtrack" : timeline.sound.filename().u8string(), 90, 51,
             w - 17);
        if (timeline.duration)
            ui.rect(86 + int(double(pos) * span / total), 44, 2, 57, {1, .74f, .32f});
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
