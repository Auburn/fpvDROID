// A GLES 3 shader program built from source, for whoever draws with one (the screen's renderer, the DVR's resize).
#pragma once
#include <GLES3/gl3.h>

#include "log.h"

namespace kp {

// One shader of the current context: "#version 300 es", then `defines` ("#define X\n" lines, or ""), then `source`
// (which has no #version line of its own). 0: it did not compile (why is in the log).
inline GLuint gl_shader(GLenum type, const char *defines, const char *source) {
  const GLuint s = glCreateShader(type);
  const char *const parts[] = {"#version 300 es\n", defines, source};
  glShaderSource(s, 3, parts, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024] = {};
    glGetShaderInfoLog(s, sizeof log - 1, nullptr, log);
    KP_LOGE("render: %s shader: %s", type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
    glDeleteShader(s);
    return 0;
  }
  return s;
}

// A program of a vertex and a fragment shader, the fragment shader's with `defines` ahead of it: one source can so
// give several programs. 0: it did not build.
inline GLuint gl_program(const char *vertex, const char *defines, const char *fragment) {
  const GLuint v = gl_shader(GL_VERTEX_SHADER, "", vertex), f = gl_shader(GL_FRAGMENT_SHADER, defines, fragment);
  GLuint p = 0;
  if (v && f) {
    p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
      char log[1024] = {};
      glGetProgramInfoLog(p, sizeof log - 1, nullptr, log);
      KP_LOGE("render: link: %s", log);
      glDeleteProgram(p);
      p = 0;
    }
  }
  if (v) glDeleteShader(v);
  if (f) glDeleteShader(f);
  return p;
}

}  // namespace kp
