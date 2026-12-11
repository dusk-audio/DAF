/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2025 Filipe Coelho <falktx@falktx.com>
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with
 * or without fee is hereby granted, provided that the above copyright notice and this
 * permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
 * TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
 * NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifdef _MSC_VER
// instantiated template classes whose methods are defined elsewhere
# pragma warning(disable:4661)
#endif

#include "../OpenGL.hpp"
#include "../Color.hpp"
#include "../ImageWidgets.hpp"

#include "WindowPrivateData.hpp"

// templated classes
#include "ImageBaseWidgets.cpp"

START_NAMESPACE_DGL

// --------------------------------------------------------------------------------------------------------------------
// Check for correct build config

#ifndef DGL_OPENGL
# error Build config error, OpenGL was NOT requested while building OpenGL3 code
#endif
#ifndef DGL_USE_OPENGL3
# error Build config error, OpenGL3 not requested while building OpenGL3 code
#endif
#ifdef DGL_CAIRO
# error Build config error, Cairo requested while building OpenGL3 code
#endif
#ifdef DGL_VULKAN
# error Build config error, Vulkan requested while building OpenGL3 code
#endif
#if defined(DGL_USE_GLES2) && defined(DGL_USE_GLES3)
# error Build config error, both GLESv2 and GLESv3 requested at the same time
#endif
#if defined(DGL_USE_GLES2) && !defined(DGL_USE_GLES)
# error Build config error, DGL_USE_GLES2 is defined but DGL_USE_GLES is not
#endif
#if defined(DGL_USE_GLES3) && !defined(DGL_USE_GLES)
# error Build config error, DGL_USE_GLES3 is defined but DGL_USE_GLES is not
#endif
#if defined(DGL_USE_GLES) && !(defined(DGL_USE_GLES2) || defined(DGL_USE_GLES3))
# error Build config error, DGL_USE_GLES is defined which requires either DGL_USE_GLES2 or DGL_USE_GLES3
#endif

// --------------------------------------------------------------------------------------------------------------------
// Load OpenGL3 symbols on Windows

#if defined(DAF_OS_WINDOWS)
# include <windows.h>
# define DGL_EXT(PROC, func) static PROC func;
DGL_EXT(PFNGLACTIVETEXTUREPROC,            glActiveTexture)
DGL_EXT(PFNGLATTACHSHADERPROC,             glAttachShader)
DGL_EXT(PFNGLBINDBUFFERPROC,               glBindBuffer)
DGL_EXT(PFNGLBLENDEQUATIONSEPARATEPROC,    glBlendEquationSeparate)
DGL_EXT(PFNGLBLENDFUNCSEPARATEPROC,        glBlendFuncSeparate)
DGL_EXT(PFNGLBUFFERDATAPROC,               glBufferData)
DGL_EXT(PFNGLCOMPILESHADERPROC,            glCompileShader)
DGL_EXT(PFNGLCREATEPROGRAMPROC,            glCreateProgram)
DGL_EXT(PFNGLCREATESHADERPROC,             glCreateShader)
DGL_EXT(PFNGLDELETEBUFFERSPROC,            glDeleteBuffers)
DGL_EXT(PFNGLDELETEPROGRAMPROC,            glDeleteProgram)
DGL_EXT(PFNGLDELETESHADERPROC,             glDeleteShader)
DGL_EXT(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray)
DGL_EXT(PFNGLENABLEVERTEXATTRIBARRAYPROC,  glEnableVertexAttribArray)
DGL_EXT(PFNGLGETATTRIBLOCATIONPROC,        glGetAttribLocation)
DGL_EXT(PFNGLGENBUFFERSPROC,               glGenBuffers)
DGL_EXT(PFNGLGETPROGRAMIVPROC,             glGetProgramiv)
DGL_EXT(PFNGLGETSHADERIVPROC,              glGetShaderiv)
DGL_EXT(PFNGLGETSHADERINFOLOGPROC,         glGetShaderInfoLog)
DGL_EXT(PFNGLGETUNIFORMLOCATIONPROC,       glGetUniformLocation)
DGL_EXT(PFNGLLINKPROGRAMPROC,              glLinkProgram)
DGL_EXT(PFNGLSHADERSOURCEPROC,             glShaderSource)
DGL_EXT(PFNGLUNIFORM1IPROC,                glUniform1i)
DGL_EXT(PFNGLUNIFORM4FVPROC,               glUniform4fv)
DGL_EXT(PFNGLUSEPROGRAMPROC,               glUseProgram)
DGL_EXT(PFNGLVERTEXATTRIBPOINTERPROC,      glVertexAttribPointer)
# ifndef DGL_USE_GLES2
// vertex array objects, needed by every draw call in a core profile (see the note further down).
// GLESv2 has none, so it does not load them.
DGL_EXT(PFNGLBINDVERTEXARRAYPROC,          glBindVertexArray)
DGL_EXT(PFNGLDELETEVERTEXARRAYSPROC,       glDeleteVertexArrays)
DGL_EXT(PFNGLGENVERTEXARRAYSPROC,          glGenVertexArrays)
# endif
# undef DGL_EXT
#endif

// --------------------------------------------------------------------------------------------------------------------

static void notImplemented(const char* const name)
{
    d_stderr2("OpenGL3 function not implemented: %s", name);
}

// --------------------------------------------------------------------------------------------------------------------
// Vertex array object handling
//
// An OpenGL 3.2+ *core* profile has no default vertex array object: name zero is not a valid VAO there, so
// glVertexAttribPointer and every draw call made with nothing bound fail with GL_INVALID_OPERATION and the draw
// is dropped without any other symptom. This bites on macOS in particular, where mac_gl.m maps a core profile
// request straight to NSOpenGLProfileVersion3_2Core with no compatibility fallback. It used not to bite on X11
// or Windows, because DGL asked for version 3.0 and GLX and WGL ignore the profile mask below 3.2, so they quietly
// handed back a compatibility context where name zero still works -- which is why this went unnoticed. DGL now
// asks for 3.2, so every desktop platform gets a core profile.
//
// One VAO is created per graphics context in createContextIfNeeded() and destroyed in destroyContext(). It is
// bound at the top of every drawing helper below rather than once per frame, because NanoVG's GL3 backend binds
// its own VAO while flushing and leaves zero bound afterwards (nanovg_gl.h), so no binding survives a NanoVG
// frame. Rebinding is a cheap state change and costs nothing per draw.
//
// GLESv2 has no vertex array objects at all (they only exist there via OES_vertex_array_object), and its name
// zero is a real default, so this is compiled out entirely for GLESv2 -- matching NanoVG, which also guards its
// glGenVertexArrays call away from the GLESv2 backend. GLESv3 does have them in core, so it uses them here.

#ifdef DGL_USE_GLES2
static inline void createVertexArray(OpenGL3GraphicsContext& gl3context) noexcept
{
    gl3context.vao = 0;
}
static inline void destroyVertexArray(OpenGL3GraphicsContext&) noexcept {}
static inline void bindVertexArray(const OpenGL3GraphicsContext&) noexcept {}
static inline void unbindVertexArray() noexcept {}
#else
static inline void createVertexArray(OpenGL3GraphicsContext& gl3context) noexcept
{
    glGenVertexArrays(1, &gl3context.vao);
}
static inline void destroyVertexArray(OpenGL3GraphicsContext& gl3context) noexcept
{
    if (gl3context.vao != 0)
    {
        glDeleteVertexArrays(1, &gl3context.vao);
        gl3context.vao = 0;
    }
}
static inline void bindVertexArray(const OpenGL3GraphicsContext& gl3context) noexcept
{
    glBindVertexArray(gl3context.vao);
}
static inline void unbindVertexArray() noexcept
{
    glBindVertexArray(0);
}
#endif

// --------------------------------------------------------------------------------------------------------------------
// Color

void Color::setFor(const GraphicsContext& context, const bool includeAlpha)
{
    const OpenGL3GraphicsContext& gl3context = static_cast<const OpenGL3GraphicsContext&>(context);

    if (gl3context.program == 0)
        return;

    const GLfloat color[4] = { red, green, blue, includeAlpha ? alpha : 1.f };
    glUniform4fv(gl3context.color, 1, color);
}

// --------------------------------------------------------------------------------------------------------------------
// Line

template<typename T>
void Line<T>::draw(const GraphicsContext& context, const T width)
{
    DAF_SAFE_ASSERT_RETURN(width != 0,);

    const OpenGL3GraphicsContext& gl3context = static_cast<const OpenGL3GraphicsContext&>(context);

    if (gl3context.program == 0)
        return;

    bindVertexArray(gl3context);

    const GLfloat x1 = (static_cast<double>(posStart.x) / gl3context.width) * 2 - 1;
    const GLfloat y1 = (static_cast<double>(posStart.y) / gl3context.height) * -2 + 1;
    const GLfloat x2 = (static_cast<double>(posEnd.x) / gl3context.width) * 2 - 1;
    const GLfloat y2 = (static_cast<double>(posEnd.y) / gl3context.height) * -2 + 1;

    glLineWidth(static_cast<GLfloat>(width));

    const GLfloat vertices[] = { x1, y1, x2, y2, };
    glBindBuffer(GL_ARRAY_BUFFER, gl3context.buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STREAM_DRAW);
    glEnableVertexAttribArray(gl3context.bounds);
    glVertexAttribPointer(gl3context.bounds, 2, GL_FLOAT, GL_FALSE, 0, nullptr);

    const GLubyte order[] = { 0, 1 };
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl3context.buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(order), order, GL_STATIC_DRAW);

    glDrawElements(GL_LINES, ARRAY_SIZE(order), GL_UNSIGNED_BYTE, nullptr);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(gl3context.bounds);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

#ifdef DGL_ALLOW_DEPRECATED_METHODS
template<typename T>
void Line<T>::draw()
{
    notImplemented("Line::draw");
}
#endif

template class Line<double>;
template class Line<float>;
template class Line<int>;
template class Line<uint>;
template class Line<short>;
template class Line<ushort>;

// --------------------------------------------------------------------------------------------------------------------
// Circle

template<typename T>
static void drawCircle(const GraphicsContext& context,
                       const Point<T>& pos,
                       const uint numSegments,
                       const float size,
                       const float sin,
                       const float cos,
                       const bool outline)
{
    #define MAX_CIRCLE_SEGMENTS 512
    DAF_SAFE_ASSERT_RETURN(numSegments >= 3 && size > 0.0f,);
    DAF_SAFE_ASSERT_RETURN(numSegments <= MAX_CIRCLE_SEGMENTS,);

    const OpenGL3GraphicsContext& gl3context = static_cast<const OpenGL3GraphicsContext&>(context);

    if (gl3context.program == 0)
        return;

    bindVertexArray(gl3context);

    const double origx = static_cast<double>(pos.getX());
    const double origy = static_cast<double>(pos.getY());
    double t;
    double x = size;
    double y = 0.0;

    GLfloat vertices[(MAX_CIRCLE_SEGMENTS + 1) * 2];
    for (uint i = 0; i < numSegments; ++i)
    {
        vertices[i * 2 + 0] = ((x + origx) / gl3context.width) * 2 - 1;
        vertices[i * 2 + 1] = ((y + origy) / gl3context.height) * -2 + 1;

        t = x;
        x = cos * x - sin * y;
        y = sin * t + cos * y;
    }

    // center position, used by the fill path as vertex numSegments; must be written before the upload
    // below or the GPU copy keeps whatever garbage was in the array
    vertices[numSegments * 2 + 0] = (origx / gl3context.width) * 2 - 1;
    vertices[numSegments * 2 + 1] = (origy / gl3context.height) * -2 + 1;

    glBindBuffer(GL_ARRAY_BUFFER, gl3context.buffers[0]);
    // 2 floats per vertex, numSegments rim vertices plus the center
    glBufferData(GL_ARRAY_BUFFER, sizeof(GLfloat) * (numSegments + 1) * 2, vertices, GL_STREAM_DRAW);
    glEnableVertexAttribArray(gl3context.bounds);
    glVertexAttribPointer(gl3context.bounds, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl3context.buffers[1]);

    if (outline)
    {
        GLushort order[MAX_CIRCLE_SEGMENTS * 2];
        for (uint i = 0; i < numSegments; ++i)
        {
            order[i * 2 + 0] = i;
            order[i * 2 + 1] = i + 1;
        }
        order[numSegments * 2 - 1] = 0;

        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLushort) * numSegments * 2, order, GL_DYNAMIC_DRAW);
        glDrawElements(GL_LINES, numSegments * 2, GL_UNSIGNED_SHORT, nullptr);
    }
    else
    {
        GLushort order[MAX_CIRCLE_SEGMENTS * 3];
        for (uint i = 0; i < numSegments; ++i)
        {
            order[i * 3 + 0] = i;
            order[i * 3 + 1] = i + 1;
            order[i * 3 + 2] = numSegments;
        }
        order[numSegments * 3 - 2] = 0;

        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLushort) * numSegments * 3, order, GL_DYNAMIC_DRAW);
        glDrawElements(GL_TRIANGLES, numSegments * 3, GL_UNSIGNED_SHORT, nullptr);
    }

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(gl3context.bounds);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

template<typename T>
void Circle<T>::draw(const GraphicsContext& context)
{
    drawCircle<T>(context, fPos, fNumSegments, fSize, fSin, fCos, false);
}

template<typename T>
void Circle<T>::drawOutline(const GraphicsContext& context, const T lineWidth)
{
    DAF_SAFE_ASSERT_RETURN(lineWidth != 0,);

    glLineWidth(static_cast<GLfloat>(lineWidth));
    drawCircle<T>(context, fPos, fNumSegments, fSize, fSin, fCos, true);
}

#ifdef DGL_ALLOW_DEPRECATED_METHODS
template<typename T>
void Circle<T>::draw()
{
    notImplemented("Circle::draw");
}

template<typename T>
void Circle<T>::drawOutline()
{
    notImplemented("Circle::drawOutline");
}
#endif

template class Circle<double>;
template class Circle<float>;
template class Circle<int>;
template class Circle<uint>;
template class Circle<short>;
template class Circle<ushort>;

// --------------------------------------------------------------------------------------------------------------------
// Triangle

template<typename T>
static void drawTriangle(const GraphicsContext& context,
                         const Point<T>& pos1,
                         const Point<T>& pos2,
                         const Point<T>& pos3,
                         const bool outline)
{
    DAF_SAFE_ASSERT_RETURN(pos1 != pos2 && pos1 != pos3,);

    const OpenGL3GraphicsContext& gl3context = static_cast<const OpenGL3GraphicsContext&>(context);

    if (gl3context.program == 0)
        return;

    bindVertexArray(gl3context);

    const GLfloat x1 = (static_cast<double>(pos1.getX()) / gl3context.width) * 2 - 1;
    const GLfloat y1 = (static_cast<double>(pos1.getY()) / gl3context.height) * -2 + 1;
    const GLfloat x2 = (static_cast<double>(pos2.getX()) / gl3context.width) * 2 - 1;
    const GLfloat y2 = (static_cast<double>(pos2.getY()) / gl3context.height) * -2 + 1;
    const GLfloat x3 = (static_cast<double>(pos3.getX()) / gl3context.width) * 2 - 1;
    const GLfloat y3 = (static_cast<double>(pos3.getY()) / gl3context.height) * -2 + 1;

    const GLfloat vertices[] = { x1, y1, x2, y2, x3, y3 };

    glBindBuffer(GL_ARRAY_BUFFER, gl3context.buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STREAM_DRAW);
    glEnableVertexAttribArray(gl3context.bounds);
    glVertexAttribPointer(gl3context.bounds, 2, GL_FLOAT, GL_FALSE, 0, nullptr);

    if (outline)
    {
        static constexpr const GLubyte order[] = { 0, 1, 1, 2, 2, 0 };
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl3context.buffers[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(order), order, GL_STATIC_DRAW);
        glDrawElements(GL_LINES, ARRAY_SIZE(order), GL_UNSIGNED_BYTE, nullptr);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }
    else
    {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    glDisableVertexAttribArray(gl3context.bounds);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

template<typename T>
void Triangle<T>::draw(const GraphicsContext& context)
{
    drawTriangle<T>(context, pos1, pos2, pos3, false);
}

template<typename T>
void Triangle<T>::drawOutline(const GraphicsContext& context, const T lineWidth)
{
    DAF_SAFE_ASSERT_RETURN(lineWidth != 0,);

    glLineWidth(static_cast<GLfloat>(lineWidth));
    drawTriangle<T>(context, pos1, pos2, pos3, true);
}

#ifdef DGL_ALLOW_DEPRECATED_METHODS
template<typename T>
void Triangle<T>::draw()
{
    notImplemented("Triangle::draw");
}

template<typename T>
void Triangle<T>::drawOutline()
{
    notImplemented("Triangle::drawOutline");
}
#endif

template class Triangle<double>;
template class Triangle<float>;
template class Triangle<int>;
template class Triangle<uint>;
template class Triangle<short>;
template class Triangle<ushort>;

// --------------------------------------------------------------------------------------------------------------------
// Rectangle

template<typename T>
static void drawRectangle(const GraphicsContext& context, const Rectangle<T>& rect, const bool outline)
{
    DAF_SAFE_ASSERT_RETURN(rect.isValid(),);

    const OpenGL3GraphicsContext& gl3context = static_cast<const OpenGL3GraphicsContext&>(context);

    if (gl3context.program == 0)
        return;

    bindVertexArray(gl3context);

    const GLfloat x = (static_cast<double>(rect.getX()) / gl3context.width) * 2 - 1;
    const GLfloat y = (static_cast<double>(rect.getY()) / gl3context.height) * -2 + 1;
    const GLfloat w = (static_cast<double>(rect.getWidth()) / gl3context.width) * 2;
    const GLfloat h = (static_cast<double>(rect.getHeight()) / gl3context.height) * -2;

    const GLfloat vertices[] = { x, y, x, y + h, x + w, y + h, x + w, y };

    glBindBuffer(GL_ARRAY_BUFFER, gl3context.buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STREAM_DRAW);
    glEnableVertexAttribArray(gl3context.bounds);
    glVertexAttribPointer(gl3context.bounds, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl3context.buffers[1]);

    if (outline)
    {
        static constexpr const GLubyte order[] = { 0, 1, 1, 2, 2, 3, 3, 0 };
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(order), order, GL_STATIC_DRAW);
        glDrawElements(GL_LINES, ARRAY_SIZE(order), GL_UNSIGNED_BYTE, nullptr);
    }
    else
    {
        static constexpr const GLubyte order[] = { 0, 1, 2, 0, 2, 3 };
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(order), order, GL_STATIC_DRAW);
        glDrawElements(GL_TRIANGLES, ARRAY_SIZE(order), GL_UNSIGNED_BYTE, nullptr);
    }

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(gl3context.bounds);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

template<typename T>
void Rectangle<T>::draw(const GraphicsContext& context)
{
    drawRectangle<T>(context, *this, false);
}

template<typename T>
void Rectangle<T>::drawOutline(const GraphicsContext& context, const T lineWidth)
{
    DAF_SAFE_ASSERT_RETURN(lineWidth != 0,);

    glLineWidth(static_cast<GLfloat>(lineWidth));
    drawRectangle<T>(context, *this, true);
}

#ifdef DGL_ALLOW_DEPRECATED_METHODS
template<typename T>
void Rectangle<T>::draw()
{
    notImplemented("Rectangle::draw");
}

template<typename T>
void Rectangle<T>::drawOutline()
{
    notImplemented("Rectangle::drawOutline");
}
#endif

template class Rectangle<double>;
template class Rectangle<float>;
template class Rectangle<int>;
template class Rectangle<uint>;
template class Rectangle<short>;
template class Rectangle<ushort>;

// --------------------------------------------------------------------------------------------------------------------
// OpenGLImage

static void setupOpenGLImage(const OpenGLImage& image, GLuint textureId)
{
    DAF_SAFE_ASSERT_RETURN(image.isValid(),);

    const ImageFormat imageFormat = image.getFormat();
    GLint intformat;

   #ifdef DGL_USE_GLES
    // GLES does not support BGR
    DAF_SAFE_ASSERT_RETURN(imageFormat != kImageFormatBGR && imageFormat != kImageFormatBGRA,);
   #endif

    glBindTexture(GL_TEXTURE_2D, textureId);

    switch (imageFormat)
    {
    case kImageFormatBGR:
    case kImageFormatRGB:
        intformat = GL_RGB;
        break;
    case kImageFormatGrayscale:
       #ifdef DGL_USE_GLES2
        intformat = GL_LUMINANCE;
       #else
        intformat = GL_RED;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
       #endif
        break;
    default:
        intformat = GL_RGBA;
        break;
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

   #ifndef DGL_USE_GLES
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);

    static const float trans[] = { 0.0f, 0.0f, 0.0f, 0.0f };
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, trans);
   #endif

    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    glTexImage2D(GL_TEXTURE_2D,
                 0,
                 intformat,
                 static_cast<GLsizei>(image.getWidth()),
                 static_cast<GLsizei>(image.getHeight()),
                 0,
                 asOpenGLImageFormat(imageFormat),
                 GL_UNSIGNED_BYTE,
                 image.getRawData());

    glBindTexture(GL_TEXTURE_2D, 0);
}

void OpenGLImage::drawAt(const GraphicsContext& context, const Point<int>& pos)
{
    if (textureId == 0 || isInvalid())
        return;

    const OpenGL3GraphicsContext& gl3context = static_cast<const OpenGL3GraphicsContext&>(context);

    if (gl3context.program == 0)
        return;

    if (! setupCalled)
    {
        setupOpenGLImage(*this, textureId);
        setupCalled = true;
    }

    bindVertexArray(gl3context);

    const GLfloat x = (static_cast<double>(pos.getX()) / gl3context.width) * 2 - 1;
    const GLfloat y = (static_cast<double>(pos.getY()) / gl3context.height) * -2 + 1;
    const GLfloat w = (static_cast<double>(getWidth()) / gl3context.width) * 2;
    const GLfloat h = (static_cast<double>(getHeight()) / gl3context.height) * -2;

    const GLfloat color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    glUniform4fv(gl3context.color, 1, color);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textureId);
    glUniform1i(gl3context.usingTexture, 1);

    const GLfloat vertices[] = {
        x, y, x, y + h, x + w, y + h, x + w, y,
        0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 1.f, 0.f,
    };
    glBindBuffer(GL_ARRAY_BUFFER, gl3context.buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STREAM_DRAW);
    glEnableVertexAttribArray(gl3context.bounds);
    glEnableVertexAttribArray(gl3context.textureMap);
    glVertexAttribPointer(gl3context.bounds, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glVertexAttribPointer(gl3context.textureMap, 2, GL_FLOAT, GL_FALSE, 0, reinterpret_cast<void*>(sizeof(GLfloat) * 8));

    static constexpr const GLubyte order[] = { 0, 1, 2, 0, 2, 3 };
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl3context.buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(order), order, GL_STATIC_DRAW);

    glDrawElements(GL_TRIANGLES, ARRAY_SIZE(order), GL_UNSIGNED_BYTE, nullptr);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(gl3context.textureMap);
    glDisableVertexAttribArray(gl3context.bounds);
    glUniform1i(gl3context.usingTexture, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
}

#ifdef DGL_USE_GLES
ImageFormat OpenGLImage::getFormat() const noexcept
{
    switch (format)
    {
    case kImageFormatBGR:
        return kImageFormatRGB;
    case kImageFormatBGRA:
        return kImageFormatRGBA;
    default:
        return format;
    }
}

const char* OpenGLImage::getRawData() const noexcept
{
    if (rawDataLast != rawData)
    {
        if (format == kImageFormatBGR || format == kImageFormatBGRA)
        {
            const uint w = size.getWidth();
            const uint h = size.getHeight();

            std::free(convertedData);

            if (format == kImageFormatBGR)
            {
                convertedData = static_cast<char*>(std::malloc(sizeof(char) * 3 * w * h));
                for (int i = 0; i < w * h; ++i)
                {
                    convertedData[i * 3 + 0] = rawData[i * 3 + 2];
                    convertedData[i * 3 + 1] = rawData[i * 3 + 1];
                    convertedData[i * 3 + 2] = rawData[i * 3 + 0];
                }
            }
            else
            {
                convertedData = static_cast<char*>(std::malloc(sizeof(char) * 4 * w * h));
                for (int i = 0; i < w * h; ++i)
                {
                    convertedData[i * 4 + 0] = rawData[i * 4 + 2];
                    convertedData[i * 4 + 1] = rawData[i * 4 + 1];
                    convertedData[i * 4 + 2] = rawData[i * 4 + 0];
                    convertedData[i * 4 + 3] = rawData[i * 4 + 3];
                }
            }
        }
        else
        {
            std::free(convertedData);
            convertedData = nullptr;
        }

        rawDataLast = rawData;
    }

    return
     #ifdef DGL_USE_GLES
      convertedData != nullptr ? convertedData :
     #endif
      rawData;
}
#endif

#ifdef DGL_ALLOW_DEPRECATED_METHODS
void OpenGLImage::draw()
{
    notImplemented("OpenGLImage::draw");
}

void OpenGLImage::drawAt(const int x, const int y)
{
    notImplemented("OpenGLImage::drawAt");
}

void OpenGLImage::drawAt(const Point<int>& pos)
{
    notImplemented("OpenGLImage::drawAt");
}
#endif

// --------------------------------------------------------------------------------------------------------------------
// ImageBaseAboutWindow

#if 0
template <>
void ImageBaseAboutWindow<OpenGLImage>::onDisplay()
{
const GraphicsContext& context(getGraphicsContext());
img.draw(context);
}
#endif

template class ImageBaseAboutWindow<OpenGLImage>;

// --------------------------------------------------------------------------------------------------------------------
// ImageBaseButton

template class ImageBaseButton<OpenGLImage>;

// --------------------------------------------------------------------------------------------------------------------
// ImageBaseKnob

template <>
void ImageBaseKnob<OpenGLImage>::PrivateData::init()
{
    glTextureId = 0;
    glGenTextures(1, &glTextureId);
}

template <>
void ImageBaseKnob<OpenGLImage>::PrivateData::cleanup()
{
    if (glTextureId == 0)
        return;

    glDeleteTextures(1, &glTextureId);
    glTextureId = 0;
}

template <>
void ImageBaseKnob<OpenGLImage>::onDisplay()
{
    const OpenGL3GraphicsContext& gl3context = static_cast<const OpenGL3GraphicsContext&>(getGraphicsContext());

    if (gl3context.program == 0)
        return;

    bindVertexArray(gl3context);

    const ImageFormat imageFormat = pData->image.getFormat();
    const float normValue = getNormalizedValue();

   #ifdef DGL_USE_GLES
    // GLES does not support BGR
    DAF_SAFE_ASSERT_RETURN(imageFormat != kImageFormatBGR && imageFormat != kImageFormatBGRA,);
   #endif

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    const GLfloat color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    glUniform4fv(gl3context.color, 1, color);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, pData->glTextureId);
    glUniform1i(gl3context.usingTexture, 1);

    if (! pData->isReady)
    {
        GLint intformat;

        switch (imageFormat)
        {
        case kImageFormatBGR:
        case kImageFormatRGB:
            intformat = GL_RGB;
            break;
        case kImageFormatGrayscale:
           #ifdef DGL_USE_GLES2
            intformat = GL_LUMINANCE;
           #else
            intformat = GL_RED;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
           #endif
            break;
        default:
            intformat = GL_RGBA;
            break;
        }

        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
       #ifndef DGL_USE_GLES
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);

        static const float trans[] = { 0.0f, 0.0f, 0.0f, 0.0f };
        glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, trans);
       #endif

        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

        uint imageDataOffset = 0;

        if (pData->rotationAngle == 0)
        {
            DAF_SAFE_ASSERT_RETURN(pData->imgLayerCount > 0,);
            DAF_SAFE_ASSERT_RETURN(normValue >= 0.0f,);

            const uint& v1(pData->isImgVertical ? pData->imgLayerWidth : pData->imgLayerHeight);
            const uint& v2(pData->isImgVertical ? pData->imgLayerHeight : pData->imgLayerWidth);

            // TODO kImageFormatGreyscale
            const uint layerDataSize   = v1 * v2 * ((imageFormat == kImageFormatBGRA ||
                                                     imageFormat == kImageFormatRGBA) ? 4 : 3);
            /*      */ imageDataOffset = layerDataSize * uint(normValue * float(pData->imgLayerCount - 1));
        }

        glTexImage2D(GL_TEXTURE_2D,
                     0,
                     intformat,
                     static_cast<GLsizei>(getWidth()),
                     static_cast<GLsizei>(getHeight()),
                     0,
                     asOpenGLImageFormat(imageFormat),
                     GL_UNSIGNED_BYTE,
                     pData->image.getRawData() + imageDataOffset);

        pData->isReady = true;
    }

    GLfloat x, y, w, h;

    if (pData->rotationAngle != 0)
    {
        // TODO
        x = -1;
        y = 1;
        w = (static_cast<double>(getWidth()) / gl3context.width) * 2;
        h = (static_cast<double>(getHeight()) / gl3context.height) * -2;
    }
    else
    {
        x = -1;
        y = 1;
        w = (static_cast<double>(getWidth()) / gl3context.width) * 2;
        h = (static_cast<double>(getHeight()) / gl3context.height) * -2;
    }

    const GLfloat vertices[] = {
        x, y, x, y + h, x + w, y + h, x + w, y,
        0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 1.f, 0.f,
    };
    glBindBuffer(GL_ARRAY_BUFFER, gl3context.buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STREAM_DRAW);
    glEnableVertexAttribArray(gl3context.bounds);
    glEnableVertexAttribArray(gl3context.textureMap);
    glVertexAttribPointer(gl3context.bounds, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glVertexAttribPointer(gl3context.textureMap, 2, GL_FLOAT, GL_FALSE, 0, reinterpret_cast<void*>(sizeof(GLfloat) * 8));

    static constexpr const GLubyte order[] = { 0, 1, 2, 0, 2, 3 };
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl3context.buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(order), order, GL_STATIC_DRAW);

    glDrawElements(GL_TRIANGLES, ARRAY_SIZE(order), GL_UNSIGNED_BYTE, nullptr);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(gl3context.textureMap);
    glDisableVertexAttribArray(gl3context.bounds);
    glUniform1i(gl3context.usingTexture, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);

    glDisable(GL_BLEND);
}

template class ImageBaseKnob<OpenGLImage>;

// --------------------------------------------------------------------------------------------------------------------
// ImageBaseSlider

template class ImageBaseSlider<OpenGLImage>;

// --------------------------------------------------------------------------------------------------------------------
// ImageBaseSwitch

template class ImageBaseSwitch<OpenGLImage>;

// --------------------------------------------------------------------------------------------------------------------

static void shaderCreationFail(const GLuint shaderErr, const GLuint shader2 = 0)
{
    if (shaderErr != 0)
    {
        GLint len = 0;
        glGetShaderiv(shaderErr, GL_INFO_LOG_LENGTH, &len);

        std::vector<GLchar> errorLog(len);
        glGetShaderInfoLog(shaderErr, len, &len, errorLog.data());

        d_stderr2("OpenGL3 shader compilation error: %s", errorLog.data());

        glDeleteShader(shaderErr);
    }

    glDeleteShader(shader2);
}

static void contextCreationFail(const GLuint program, const GLuint shader1, const GLuint shader2)
{
    glDeleteProgram(program);
    glDeleteShader(shader1);
    glDeleteShader(shader2);
}

void Window::PrivateData::createContextIfNeeded()
{
    // graphicsContext is a raw byte array sized by hand, so make outgrowing it a build error rather
    // than a silent write over whatever Window::PrivateData keeps after it
    static_assert(sizeof(OpenGL3GraphicsContext) <= kGraphicsContextSize,
                  "OpenGL3GraphicsContext outgrew Window::PrivateData::graphicsContext, enlarge it");
    static_assert(alignof(OpenGL3GraphicsContext) <= kGraphicsContextAlign,
                  "OpenGL3GraphicsContext needs more alignment than Window::PrivateData::graphicsContext has");

    OpenGL3GraphicsContext& gl3context = reinterpret_cast<OpenGL3GraphicsContext&>(graphicsContext);

    if (gl3context.program != 0)
        return;

    // Everything below goes into whichever context is current, so it must be this view's. Where that
    // cannot be asked, trust the caller. Windows in particular reports a failed wglMakeCurrent as a
    // successful enter, and with no context current glCreateShader just returns 0. Leaving the
    // program at zero is not an error: the next call with the context current creates it.
    if (! puglBackendIsCurrent(view, true))
        return;

#if defined(DAF_OS_WINDOWS)
# if defined(__GNUC__) && (__GNUC__ >= 9)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wcast-function-type"
# endif
    static bool needsInit = true;
    // A pre-OpenGL-3 Windows implementation legitimately has none of these
    // entry points. Leave the context's program at zero so the caller can
    // refuse that renderer without reporting a framework assertion. Keep
    // needsInit set until a complete load succeeds so a later context can retry.
# define DGL_EXT(PROC, func) \
      if (needsInit) func = (PROC) wglGetProcAddress ( #func ); \
      if (func == nullptr) return;
# define DGL_EXT2(PROC, func, fallback) \
      if (needsInit) { \
        func = (PROC) wglGetProcAddress ( #func ); \
        if (func == nullptr) func = (PROC) wglGetProcAddress ( #fallback ); \
      } if (func == nullptr) return;
DGL_EXT(PFNGLACTIVETEXTUREPROC,            glActiveTexture)
DGL_EXT(PFNGLATTACHSHADERPROC,             glAttachShader)
DGL_EXT(PFNGLBINDBUFFERPROC,               glBindBuffer)
DGL_EXT(PFNGLBLENDEQUATIONSEPARATEPROC,    glBlendEquationSeparate)
DGL_EXT(PFNGLBLENDFUNCSEPARATEPROC,        glBlendFuncSeparate)
DGL_EXT(PFNGLBUFFERDATAPROC,               glBufferData)
DGL_EXT(PFNGLCOMPILESHADERPROC,            glCompileShader)
DGL_EXT(PFNGLCREATEPROGRAMPROC,            glCreateProgram)
DGL_EXT(PFNGLCREATESHADERPROC,             glCreateShader)
DGL_EXT(PFNGLDELETEBUFFERSPROC,            glDeleteBuffers)
DGL_EXT(PFNGLDELETEPROGRAMPROC,            glDeleteProgram)
DGL_EXT(PFNGLDELETESHADERPROC,             glDeleteShader)
DGL_EXT(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray)
DGL_EXT(PFNGLENABLEVERTEXATTRIBARRAYPROC,  glEnableVertexAttribArray)
DGL_EXT(PFNGLGETATTRIBLOCATIONPROC,        glGetAttribLocation)
DGL_EXT(PFNGLGENBUFFERSPROC,               glGenBuffers)
DGL_EXT(PFNGLGETPROGRAMIVPROC,             glGetProgramiv)
DGL_EXT(PFNGLGETSHADERIVPROC,              glGetShaderiv)
DGL_EXT(PFNGLGETSHADERINFOLOGPROC,         glGetShaderInfoLog)
DGL_EXT(PFNGLGETUNIFORMLOCATIONPROC,       glGetUniformLocation)
DGL_EXT(PFNGLLINKPROGRAMPROC,              glLinkProgram)
DGL_EXT(PFNGLSHADERSOURCEPROC,             glShaderSource)
DGL_EXT(PFNGLUNIFORM1IPROC,                glUniform1i)
DGL_EXT(PFNGLUNIFORM4FVPROC,               glUniform4fv)
DGL_EXT(PFNGLUSEPROGRAMPROC,               glUseProgram)
DGL_EXT(PFNGLVERTEXATTRIBPOINTERPROC,      glVertexAttribPointer)
# ifndef DGL_USE_GLES2
DGL_EXT(PFNGLBINDVERTEXARRAYPROC,          glBindVertexArray)
DGL_EXT(PFNGLDELETEVERTEXARRAYSPROC,       glDeleteVertexArrays)
DGL_EXT(PFNGLGENVERTEXARRAYSPROC,          glGenVertexArrays)
# endif
# undef DGL_EXT
# undef DGL_EXT2
    needsInit = false;
# if defined(__GNUC__) && (__GNUC__ >= 9)
#  pragma GCC diagnostic pop
# endif
#endif

    int status;

    const GLuint fragment = glCreateShader(GL_FRAGMENT_SHADER);
    DAF_SAFE_ASSERT_RETURN(fragment != 0, shaderCreationFail(fragment));

    const GLuint vertex = glCreateShader(GL_VERTEX_SHADER);
    DAF_SAFE_ASSERT_RETURN(vertex != 0, shaderCreationFail(vertex, fragment));

    const GLuint program = glCreateProgram();
    DAF_SAFE_ASSERT_RETURN(program != 0,);

    // Shader dialect per header. The two shaders below are identical apart from the spelling of stage inputs,
    // stage outputs, the fragment colour and the texture lookup, so those four are tokens rather than two full
    // copies of every shader.
    //
    // "#version 100" (GLESv2) only has attribute/varying/gl_FragColor/texture2D.
    // "#version 300 es" (GLESv3) only has in/out, a user-declared fragment output, and texture().
    // "#version 150 core" (desktop GL3 core) is the same as GLESv3: attribute, varying, gl_FragColor and
    // texture2D were deprecated in GLSL 1.30 and *removed* in the 1.40/1.50 core profile (GLSL 1.50.11 spec,
    // "Summary of Deprecations and Removals" -- gl_FragColor and texture2D go in section 9, attribute and
    // varying in section 8), so a conforming core-profile compiler rejects them. Writing the GLESv2 spelling
    // under a "core" header, as this used to, is invalid GLSL even though Mesa accepts it -- which is exactly
    // why it survived: X11 handed DGL a compatibility context (see the vertex array note above), so Linux never
    // compiled these shaders under a strict core-profile front end. Apple's does reject them, and macOS now
    // defaults to this renderer.
   #if defined(DGL_USE_GLES2)
    #define DGL_SHADER_HEADER    "#version 100\n"
    #define DGL_SHADER_IN        "attribute"    // vertex stage input
    #define DGL_SHADER_VARY_OUT  "varying"      // vertex -> fragment, as written by the vertex shader
    #define DGL_SHADER_VARY_IN   "varying"      // vertex -> fragment, as read by the fragment shader
    #define DGL_SHADER_FRAG_DECL ""             // gl_FragColor is built in, nothing to declare
    #define DGL_SHADER_FRAG_OUT  "gl_FragColor"
    #define DGL_SHADER_TEXTURE   "texture2D"
   #else
    #if defined(DGL_USE_GLES3)
     #define DGL_SHADER_HEADER   "#version 300 es\n"
    #else
     #define DGL_SHADER_HEADER   "#version 150 core\n"
    #endif
    #define DGL_SHADER_IN        "in"
    #define DGL_SHADER_VARY_OUT  "out"
    #define DGL_SHADER_VARY_IN   "in"
    #define DGL_SHADER_FRAG_DECL "out vec4 FragColor;"
    #define DGL_SHADER_FRAG_OUT  "FragColor"
    #define DGL_SHADER_TEXTURE   "texture"
   #endif

    {
        // the default float precision statement is required by GLES fragment shaders and, since GLSL 1.30,
        // accepted and ignored by desktop GL, so it can stay unconditional
        static constexpr const char* const src = DGL_SHADER_HEADER
            "precision mediump float;"
            "uniform vec4 color;"
            "uniform sampler2D stex;"
            "uniform bool texok;"
            DGL_SHADER_VARY_IN " vec2 vtex;"
            DGL_SHADER_FRAG_DECL
            "void main() { " DGL_SHADER_FRAG_OUT " = texok ? " DGL_SHADER_TEXTURE "(stex, vtex) : color; }";

        glShaderSource(fragment, 1, &src, nullptr);
        glCompileShader(fragment);

        glGetShaderiv(fragment, GL_COMPILE_STATUS, &status);
        DAF_SAFE_ASSERT_RETURN(status != 0, contextCreationFail(program, fragment, vertex));
    }

    {
        static constexpr const char* const src = DGL_SHADER_HEADER
            DGL_SHADER_IN " vec4 pos;"
            DGL_SHADER_IN " vec2 tex;"
            DGL_SHADER_VARY_OUT " vec2 vtex;"
            "void main() { gl_Position = pos; vtex = tex; }";

        glShaderSource(vertex, 1, &src, nullptr);
        glCompileShader(vertex);

        glGetShaderiv(vertex, GL_COMPILE_STATUS, &status);
        DAF_SAFE_ASSERT_RETURN(status != 0, contextCreationFail(program, fragment, vertex));
    }

    glAttachShader(program, fragment);
    glAttachShader(program, vertex);
    glLinkProgram(program);

    glGetProgramiv(program, GL_LINK_STATUS, &status);
    DAF_SAFE_ASSERT_RETURN(status != 0, contextCreationFail(program, fragment, vertex));

    glGenBuffers(2, gl3context.buffers);
    DAF_SAFE_ASSERT_RETURN(gl3context.buffers[0] != 0, contextCreationFail(program, fragment, vertex));
    DAF_SAFE_ASSERT_RETURN(gl3context.buffers[1] != 0, contextCreationFail(program, fragment, vertex));

    // no default vertex array object exists in a core profile, see the note near the top of this file
    createVertexArray(gl3context);

    glDeleteShader(fragment);
    glDeleteShader(vertex);

    gl3context.program = program;
    gl3context.color = glGetUniformLocation(gl3context.program, "color");
    gl3context.usingTexture = glGetUniformLocation(gl3context.program, "texok");
    gl3context.bounds = glGetAttribLocation(gl3context.program, "pos");
    gl3context.textureMap = glGetAttribLocation(gl3context.program, "tex");
}

void Window::PrivateData::destroyContext()
{
    OpenGL3GraphicsContext& gl3context = reinterpret_cast<OpenGL3GraphicsContext&>(graphicsContext);

    if (gl3context.program == 0)
        return;

    // Called as the window goes away, where nothing has entered its context (a plugin window has
    // already left it). The names only mean something in this view's context: deleted elsewhere,
    // they are leaked here and may take out another context's objects.
    const bool entered = view != nullptr && ! puglBackendIsCurrent(view, false) && puglBackendEnter(view);

    if (puglBackendIsCurrent(view, true))
    {
        destroyVertexArray(gl3context);
        glDeleteBuffers(2, gl3context.buffers);
        glDeleteProgram(gl3context.program);
    }

    gl3context.program = 0;
    gl3context.vao = 0;

    if (entered)
        puglBackendLeave(view);
}

bool Window::PrivateData::startContext()
{
    OpenGL3GraphicsContext& gl3context = reinterpret_cast<OpenGL3GraphicsContext&>(graphicsContext);

    // No program means the context could not provide what this renderer needs (a pre-3.0 legacy
    // context on Windows leaves the entry points unloaded) or it was not current yet; drawing now
    // would call through null function pointers, so this frame is skipped.
    if (gl3context.program == 0)
        return false;

    const PuglArea size = puglGetSizeHint(view, PUGL_CURRENT_SIZE);

    gl3context.width = size.width;
    gl3context.height = size.height;
    glUseProgram(gl3context.program);

    // so that custom onDisplay() code drawing through context.bounds/buffers has a valid VAO bound too
    bindVertexArray(gl3context);
    return true;
}

void Window::PrivateData::endContext()
{
    unbindVertexArray();
    glUseProgram(0);
}

void Window::PrivateData::drawHostCover(const float alpha)
{
    const OpenGL3GraphicsContext& gl3context = reinterpret_cast<const OpenGL3GraphicsContext&>(graphicsContext);

    if (gl3context.program == 0 || gl3context.width == 0 || gl3context.height == 0)
        return;

    // The UI's own renderer may leave another program bound and clipping or blending set its way.
    GLboolean blendEnabled;
    GLint srcRGB, dstRGB, srcAlpha, dstAlpha, equationRGB, equationAlpha;
    glGetBooleanv(GL_BLEND, &blendEnabled);
    glGetIntegerv(GL_BLEND_SRC_RGB, &srcRGB);
    glGetIntegerv(GL_BLEND_DST_RGB, &dstRGB);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcAlpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dstAlpha);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &equationRGB);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &equationAlpha);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean stencil = glIsEnabled(GL_STENCIL_TEST);
    const GLboolean depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean cull = glIsEnabled(GL_CULL_FACE);

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glViewport(0, 0, static_cast<GLsizei>(gl3context.width), static_cast<GLsizei>(gl3context.height));

    glUseProgram(gl3context.program);
    glUniform1i(gl3context.usingTexture, 0);
    const GLfloat color[4] = { 0.f, 0.f, 0.f, alpha };
    glUniform4fv(gl3context.color, 1, color);
    drawRectangle(getGraphicsContext(),
                  Rectangle<int>(0, 0, static_cast<int>(gl3context.width), static_cast<int>(gl3context.height)),
                  false);

    if (cull) glEnable(GL_CULL_FACE);
    if (depth) glEnable(GL_DEPTH_TEST);
    if (stencil) glEnable(GL_STENCIL_TEST);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (! blendEnabled) glDisable(GL_BLEND);
    glBlendEquationSeparate(static_cast<GLenum>(equationRGB), static_cast<GLenum>(equationAlpha));
    glBlendFuncSeparate(static_cast<GLenum>(srcRGB), static_cast<GLenum>(dstRGB),
                        static_cast<GLenum>(srcAlpha), static_cast<GLenum>(dstAlpha));
}

// --------------------------------------------------------------------------------------------------------------------

END_NAMESPACE_DGL
