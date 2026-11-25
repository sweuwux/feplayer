#include "text_render.h"
#include <vector>
#include <cstring>
#include <android/log.h>

namespace text_render {

    namespace {
        GLuint program = 0;
        GLuint vao = 0;
        GLuint vbo = 0;
        GLuint ebo = 0;

        GLint uViewProjLoc = -1;
        GLint uAtlasLoc = -1;
        GLint uPxRangeLoc = -1;

        size_t maxCapacity = 0;

        const char* vertex = R"(#version 300 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aTexCoord;
layout(location = 2) in vec4 aColor;

uniform mat4 uViewProj;

out vec2 vTexCoord;
out vec4 vColor;

void main() {
    gl_Position = uViewProj * vec4(aPos, 1.0);
    vTexCoord = aTexCoord;
    vColor = aColor;
}
        )";

        // MSDF
        const char* fragment = R"(#version 300 es
precision highp float;

in vec2 vTexCoord;
in vec4 vColor;

uniform sampler2D uAtlas;
uniform float uPxRange;

out vec4 fragColor;

float median(float r, float g, float b) {
    return max(min(r, g), min(max(r, g), b));
}

float screenPxRange() {
    vec2 unitRange = vec2(uPxRange) / vec2(textureSize(uAtlas, 0));
    vec2 screenTexSize = vec2(1.0) / fwidth(vTexCoord);
    return max(0.5 * dot(unitRange, screenTexSize), 1.0);
}

void main() {
    float sd = texture(uAtlas, vTexCoord).r;
    float screenPxDistance = screenPxRange() * (sd - 0.5);
    float opacity = clamp(screenPxDistance + 0.5, 0.0, 1.0);

    if (opacity <= 0.001) discard;
    fragColor = vec4(vColor.rgb, vColor.a * opacity);
}

        )";

        GLuint compileShader(GLenum type, const char* src) {
            GLuint shader = glCreateShader(type);
            glShaderSource(shader, 1, &src, nullptr);
            glCompileShader(shader);

            GLint ok = 0;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
            if (!ok) {
                GLint maxLength = 0;
                glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &maxLength);

                if (maxLength > 0) {
                    std::vector<GLchar> errorLog(maxLength);
                    glGetShaderInfoLog(shader, maxLength, &maxLength, &errorLog[0]);

                    __android_log_print(ANDROID_LOG_ERROR, "FePlayerText", "Shader compile error (%s): %s",
                                        type == GL_VERTEX_SHADER ? "VS" : "FS", &errorLog[0]);
                }
            }
            return shader;
        }

    }

    void init(size_t maxGlyphsPerBatch) {
        maxCapacity = maxGlyphsPerBatch;

        GLuint vs = compileShader(GL_VERTEX_SHADER, vertex);
        GLuint fs = compileShader(GL_FRAGMENT_SHADER, fragment);
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
        glDeleteShader(vs);
        glDeleteShader(fs);

        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[512];
            glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            __android_log_print(ANDROID_LOG_ERROR, "FePlayerText", "Shader link error: %s", log);
        }

        uViewProjLoc = glGetUniformLocation(program, "uViewProj");
        uAtlasLoc = glGetUniformLocation(program, "uAtlas");
        uPxRangeLoc = glGetUniformLocation(program, "uPxRange");

        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vbo);
        glGenBuffers(1, &ebo);

        glBindVertexArray(vao);

        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, maxCapacity * sizeof(GlyphQuad), nullptr, GL_STREAM_DRAW);

        // Индексы на все глифы сразу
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

        constexpr GLsizei stride = sizeof(GlyphVertex);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(GlyphVertex, x));

        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(GlyphVertex, u));

        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void*)offsetof(GlyphVertex, color));

        glBindVertexArray(0);
    }

    void renderGlyphBatch(
            std::span<const GlyphQuad> glyphs,
            GLuint msdfAtlasTexture,
            const float* viewProjMatrix4x4,
            float pxRange
    ) {
        if (glyphs.empty() || !program) return;

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        glUseProgram(program);
        glUniformMatrix4fv(uViewProjLoc, 1, GL_FALSE, viewProjMatrix4x4);
        glUniform1f(uPxRangeLoc, pxRange);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, msdfAtlasTexture);
        glUniform1i(uAtlasLoc, 0);

        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);

        // Отрисовка чанками
        size_t offset = 0;
        while (offset < glyphs.size()) {
            size_t count = std::min(glyphs.size() - offset, maxCapacity);
            size_t byteSize = count * sizeof(GlyphQuad);

            glBufferData(GL_ARRAY_BUFFER, maxCapacity * sizeof(GlyphQuad), nullptr, GL_STREAM_DRAW);
            glBufferSubData(GL_ARRAY_BUFFER, 0, byteSize, glyphs.data() + offset);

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