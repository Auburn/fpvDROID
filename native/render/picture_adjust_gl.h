// fpvDROID: the picture's adjustments (picture_adjust.h) in a GLES 3 fragment shader: the part of its source that does
// them, and the uniforms that carry AdjustTerms. Each shader that draws the picture (video_renderer.cpp: the screen;
// dvr_resample.h: the DVR's clips) puts kAdjustGlsl ahead of its main(), after its precision line, samples the four
// pixels beside a pixel where adj_sharpen > 0, and calls adjust(c, around) before laying anything over the picture.
#pragma once
#include <GLES3/gl3.h>

#include "picture_adjust.h"

namespace kp {

inline constexpr const char *kAdjustGlsl = R"(
uniform int adj_on;
uniform mat3 adj_m;
uniform float adj_offset;
uniform float adj_power;
uniform float adj_sharpen;
vec3 adjust(vec3 c, vec3 around) {
  if (adj_on == 0) return c;
  if (adj_sharpen > 0.0) c += adj_sharpen * (c - around);
  c = clamp(adj_m * c + adj_offset, 0.0, 1.0);
  return adj_power == 1.0 ? c : pow(c, vec3(adj_power));
}
)";

// A program's adjustment uniforms. find() once it is linked; set() with it in use.
struct AdjustUniforms {
  GLint on = -1, m = -1, offset = -1, power = -1, sharpen = -1;
  void find(GLuint program) {
    on = glGetUniformLocation(program, "adj_on");
    m = glGetUniformLocation(program, "adj_m");
    offset = glGetUniformLocation(program, "adj_offset");
    power = glGetUniformLocation(program, "adj_power");
    sharpen = glGetUniformLocation(program, "adj_sharpen");
  }
  void set(const AdjustTerms &t) const {
    glUniform1i(on, t.on ? 1 : 0);
    if (!t.on) return;
    glUniformMatrix3fv(m, 1, GL_FALSE, t.m.data());
    glUniform1f(offset, t.offset);
    glUniform1f(power, t.power);
    glUniform1f(sharpen, t.sharpen);
  }
};

}  // namespace kp
