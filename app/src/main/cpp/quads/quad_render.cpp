#include "quad_render.h"
#include <vector>
#include <algorithm>
#include <android/log.h>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FePlayerQuad", __VA_ARGS__)

namespace quad_render {

    namespace {
        GLuint program = 0;
        GLuint vao = 0;
        GLuint vbo = 0;
        GLuint ebo = 0;
        GLint uViewProjLoc = -1;
        size_t maxCapacity = 0;

        const char* vertex = R"(#version 300 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aLocalPos;
layout(location = 2) in vec3 aBoxParams; // x = halfW, y = halfH, z = radius
layout(location = 3) in vec4 aColor;

uniform mat4 uViewProj;

out vec2 vLocalPos;
out vec3 vBoxParams;
out vec4 vColor;

void main() {
    gl_Position = uViewProj * vec4(aPos, 1.0);
    vLocalPos = aLocalPos;
    vBoxParams = aBoxParams;
    vColor = aColor;
}
        )";

        const char* fragment = R"(#version 300 es
precision highp float;

in vec2 vLocalPos;
in vec3 vBoxParams;
in vec4 vColor;

out vec4 fragColor;

float sdRoundedBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

void main() {
    vec2 halfSize = vBoxParams.xy;
    float radius = min(vBoxParams.z, min(halfSize.x, halfSize.y));
    vec2 pixelPos = vLocalPos * halfSize;

    float dist = sdRoundedBox(pixelPos, halfSize, radius);
    float alpha = 1.0 - smoothstep(-0.75, 0.75, dist);

    if (alpha <= 0.001) discard;
    fragColor = vec4(vColor.rgb, vColor.a * alpha);
}
        )";

        GLuint compileShader(GLenum type, const char* src) {
            GLuint shader = glCreateShader(type);
            glShaderSource(shader, 1, &src, nullptr);
            glCompileShader(shader);

            GLint ok = 0;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
            if (!ok) {
                char log[512];
                glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
                LOGE("Quad shader error: %s", log);
            }
            return shader;
        }
    }

    void init(size_t maxQuadsPerBatch) {
        maxCapacity = maxQuadsPerBatch;

        GLuint vs = compileShader(GL_VERTEX_SHADER, vertex);
        GLuint fs = compileShader(GL_FRAGMENT_SHADER, fragment);
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
        glDeleteShader(vs);
        glDeleteShader(fs);

        uViewProjLoc = glGetUniformLocation(program, "uViewProj");

        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vbo);
        glGenBuffers(1, &ebo);

        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, maxCapacity * sizeof(RoundedQuad), nullptr, GL_STREAM_DRAW);

        std::vector<uint32_t> indices(maxCapacity * 6);
        for (size_t i = 0; i < maxCapacity; i++) {
            uint32_t vOffset = static_cast<uint32_t>(i * 4);
            size_t iOffset = i * 6;
            indices[iOffset + 0] = vOffset + 0;
            indices[iOffset + 1] = vOffset + 1;
            indices[iOffset + 2] = vOffset + 2;
            indices[iOffset + 3] = vOffset + 2;
            indices[iOffset + 4] = vOffset + 3;
            indices[iOffset + 5] = vOffset + 0;
        }

        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(uint32_t), indices.data(), GL_STATIC_DRAW);

        constexpr GLsizei stride = sizeof(QuadVertex);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(QuadVertex, x));

        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(QuadVertex, localX));

        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(QuadVertex, halfW));

        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void*)offsetof(QuadVertex, color));

        glBindVertexArray(0);
    }

    void renderQuadBatch(std::span<const RoundedQuad> quads, const float* viewProjMatrix4x4) {
        if (quads.empty() || !program) return;

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        glUseProgram(program);
        glUniformMatrix4fv(uViewProjLoc, 1, GL_FALSE, viewProjMatrix4x4);

        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);

        size_t offset = 0;
        while (offset < quads.size()) {
            size_t count = std::min(quads.size() - offset, maxCapacity);
            size_t byteSize = count * sizeof(RoundedQuad);

            glBufferData(GL_ARRAY_BUFFER, maxCapacity * sizeof(RoundedQuad), nullptr, GL_STREAM_DRAW);
            glBufferSubData(GL_ARRAY_BUFFER, 0, byteSize, quads.data() + offset);

            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(count * 6), GL_UNSIGNED_INT, nullptr);
            offset += count;
        }

        glBindVertexArray(0);
    }

    void release() {
        if (ebo) glDeleteBuffers(1, &ebo);
        if (vbo) glDeleteBuffers(1, &vbo);
        if (vao) glDeleteVertexArrays(1, &vao);
        if (program) glDeleteProgram(program);
        ebo = vbo = vao = program = 0;
    }

}