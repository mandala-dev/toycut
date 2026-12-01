#pragma once
#include "media.hpp"
#include <SDL3/SDL_opengl.h>
#include <map>
struct Renderer {
    Renderer();
    ~Renderer();
    void validate(const std::filesystem::path &path);
    void process(Timeline &timeline, Handle frame, int position, bool readback);
    void show(int x, int y, int width, int height);
    std::string warning;

  private:
    struct GL;
    std::unique_ptr<GL> gl;
    struct Program {
        GLuint id;
        bool nearest, repeat;
    };
    std::map<std::filesystem::path, Program> effects;
    std::map<std::filesystem::path, std::string> errors;
    GLuint copy = 0, textures[3]{}, fbo = 0, vao = 0, result = 0;
    std::vector<unsigned char> rows;
    GLuint compile(const std::string &fragment);
};
