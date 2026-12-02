#include "render.hpp"
#include "shader_source.hpp"
#include <algorithm>
#include <cstring>
struct Renderer::GL {
    template <class T> static T proc(const char *name) {
        auto p = SDL_GL_GetProcAddress(name);
        if (!p)
            throw std::runtime_error(std::string("Missing GL function ") + name);
        return reinterpret_cast<T>(p);
    }
#define GLFN(TYPE, NAME) TYPE NAME = proc<TYPE>("gl" #NAME)
    GLFN(PFNGLCREATESHADERPROC, CreateShader);
    GLFN(PFNGLSHADERSOURCEPROC, ShaderSource);
    GLFN(PFNGLCOMPILESHADERPROC, CompileShader);
    GLFN(PFNGLGETSHADERIVPROC, GetShaderiv);
    GLFN(PFNGLGETSHADERINFOLOGPROC, GetShaderInfoLog);
    GLFN(PFNGLDELETESHADERPROC, DeleteShader);
    GLFN(PFNGLCREATEPROGRAMPROC, CreateProgram);
    GLFN(PFNGLATTACHSHADERPROC, AttachShader);
    GLFN(PFNGLLINKPROGRAMPROC, LinkProgram);
    GLFN(PFNGLGETPROGRAMIVPROC, GetProgramiv);
    GLFN(PFNGLGETPROGRAMINFOLOGPROC, GetProgramInfoLog);
    GLFN(PFNGLDELETEPROGRAMPROC, DeleteProgram);
    GLFN(PFNGLUSEPROGRAMPROC, UseProgram);
    GLFN(PFNGLGETUNIFORMLOCATIONPROC, GetUniformLocation);
    GLFN(PFNGLUNIFORM1FPROC, Uniform1f);
    GLFN(PFNGLUNIFORM1IPROC, Uniform1i);
    GLFN(PFNGLUNIFORM3FPROC, Uniform3f);
    GLFN(PFNGLACTIVETEXTUREPROC, ActiveTexture);
    GLFN(PFNGLGENVERTEXARRAYSPROC, GenVertexArrays);
    GLFN(PFNGLBINDVERTEXARRAYPROC, BindVertexArray);
    GLFN(PFNGLDELETEVERTEXARRAYSPROC, DeleteVertexArrays);
    GLFN(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers);
    GLFN(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer);
    GLFN(PFNGLFRAMEBUFFERTEXTURE2DPROC, FramebufferTexture2D);
    GLFN(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus);
    GLFN(PFNGLDELETEFRAMEBUFFERSPROC, DeleteFramebuffers);
#undef GLFN
};
static const char *vertex = R"(#version 330 core
out vec2 uv;
void main(){
    uv=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
    gl_Position=vec4(uv*2.-1.,0,1);
})";
GLuint Renderer::compile(const std::string &fragment) {
    GLuint program = gl->CreateProgram();
    try {
        auto attach = [&](GLenum type, const char *code) {
            GLuint shader = gl->CreateShader(type);
            gl->ShaderSource(shader, 1, &code, nullptr);
            gl->CompileShader(shader);
            GLint ok;
            gl->GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
            gl->AttachShader(program, shader);
            gl->DeleteShader(shader);
            if (!ok) {
                char log[4096]{};
                gl->GetShaderInfoLog(shader, sizeof(log), nullptr, log);
                throw std::runtime_error(log);
            }
        };
        attach(GL_VERTEX_SHADER, vertex);
        attach(GL_FRAGMENT_SHADER, fragment.c_str());
        gl->LinkProgram(program);
        GLint ok;
        gl->GetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[4096]{};
            gl->GetProgramInfoLog(program, sizeof(log), nullptr, log);
            throw std::runtime_error(log);
        }
    } catch (...) {
        gl->DeleteProgram(program);
        throw;
    }
    return program;
}
Renderer::Renderer() : gl(std::make_unique<GL>()), rows(Width * Height * 4) {
    copy = compile("#version 330 core\nin vec2 uv; uniform sampler2D image; out vec4 pixel; void "
                   "main(){pixel=texture(image,uv);}");
    gl->GenVertexArrays(1, &vao);
    gl->GenFramebuffers(1, &fbo);
    glGenTextures(3, textures);
    for (auto texture : textures) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, Width, Height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
}
Renderer::~Renderer() {
    for (auto &pair : effects)
        gl->DeleteProgram(pair.second.id);
    gl->DeleteProgram(copy);
    gl->DeleteFramebuffers(1, &fbo);
    gl->DeleteVertexArrays(1, &vao);
    glDeleteTextures(3, textures);
}
void Renderer::validate(const fs::path &path) {
    if (effects.count(path))
        return;
    auto pass = loadShader(path)[4].value();
    auto channel = pass.channels[0].value_or(ShaderChannel{});
    if (pass.channels[0] && channel.flip)
        throw std::runtime_error("vflip=yes is unsupported");
    effects.emplace(path, Program{compile(pass.source),
                                  pass.channels[0] && channel.filter == ShaderChannel::Filter::nearest,
                                  bool(pass.channels[0]) && channel.repeat});
}
void Renderer::process(Timeline &t, Handle f, int pos, bool readback) {
    unsigned char *pixels = nullptr;
    int format = 2, w = Width, h = Height;
    if (t.m.frame_get_image(f, &pixels, &format, &w, &h, readback) || !pixels || format != 2 || w != Width ||
        h != Height)
        throw std::runtime_error("MLT could not provide a 720p RGBA frame");
    for (int y = 0; y < h; ++y)
        std::memcpy(rows.data() + (h - 1 - y) * w * 4, pixels + y * w * 4, w * 4);
    gl->ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rows.data());
    gl->BindVertexArray(vao);
    gl->BindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    int input = 0, local = 0;
    int index = t.locate(pos, local);
    if (index < 0) {
        warning.clear();
        result = textures[0];
        gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    const auto &clip = t.picture[index];
    warning.clear();
    for (const auto &effect : clip.effects) {
        if (!effect.enabled || effect.mix == 0)
            continue;
        if (!effects.count(effect.path) && !errors.count(effect.path)) {
            try {
                validate(effect.path);
            } catch (const std::exception &e) {
                errors[effect.path] = e.what();
            }
        }
        if (!effects.count(effect.path)) {
            warning = errors.at(effect.path);
            continue;
        }
        auto p = effects.at(effect.path);
        int target = input == 1 ? 2 : 1;
        gl->FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[target], 0);
        if (gl->CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Incomplete effect framebuffer");
        glBindTexture(GL_TEXTURE_2D, textures[input]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, p.nearest ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, p.nearest ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, p.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, p.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        gl->UseProgram(p.id);
        auto loc = [&](const char *n) { return gl->GetUniformLocation(p.id, n); };
        gl->Uniform1f(loc("amount"), effect.mix);
        gl->Uniform1i(loc("iFrame"), clip.first + local);
        gl->Uniform1f(loc("iTime"), float(clip.first + local) / Fps);
        gl->Uniform1f(loc("iTimeDelta"), 1.f / Fps);
        gl->Uniform1f(loc("iFrameRate"), Fps);
        gl->Uniform3f(loc("iResolution"), w, h, 1);
        gl->Uniform3f(loc("iChannelResolution[0]"), w, h, 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        input = target;
    }
    result = textures[input];
    if (input && readback) {
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rows.data());
        for (int y = 0; y < h; ++y)
            std::memcpy(pixels + y * w * 4, rows.data() + (h - 1 - y) * w * 4, w * 4);
    }
    gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
}
void Renderer::show(int x, int y, int w, int h) {
    if (!result)
        return;
    glViewport(x, y, w, h);
    gl->UseProgram(copy);
    gl->BindVertexArray(vao);
    gl->ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, result);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}
