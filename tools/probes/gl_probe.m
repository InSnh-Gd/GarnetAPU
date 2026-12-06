/* SPDX-License-Identifier: MIT
 * Offscreen OpenGL (CGL) FBO clear & bit-exact readback probe for GarnetAPU.
 */
#import <Foundation/Foundation.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <stdint.h>
#include <stdio.h>

int main(void) {
    CGLPixelFormatAttribute attrs[] = {
        kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core,
        kCGLPFAAccelerated,
        kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
        kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
        (CGLPixelFormatAttribute)0
    };

    CGLPixelFormatObj pix = NULL;
    GLint npix = 0;
    CGLError err = CGLChoosePixelFormat(attrs, &pix, &npix);
    if (err != kCGLNoError || !pix) {
        fprintf(stderr, "FAIL: CGLChoosePixelFormat err=%d\n", (int)err);
        return 1;
    }

    CGLContextObj ctx = NULL;
    err = CGLCreateContext(pix, NULL, &ctx);
    CGLDestroyPixelFormat(pix);
    if (err != kCGLNoError || !ctx) {
        fprintf(stderr, "FAIL: CGLCreateContext err=%d\n", (int)err);
        return 1;
    }
    CGLSetCurrentContext(ctx);

    const char *vendor   = (const char *)glGetString(GL_VENDOR);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version  = (const char *)glGetString(GL_VERSION);
    printf("GL: vendor=\"%s\" renderer=\"%s\" version=\"%s\"\n",
           vendor ? vendor : "?", renderer ? renderer : "?", version ? version : "?");

    GLuint fbo = 0, tex = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "FAIL: incomplete OpenGL FBO\n");
        CGLDestroyContext(ctx);
        return 1;
    }

    glViewport(0, 0, 64, 64);
    glClearColor(0x22 / 255.0f, 0x66 / 255.0f, 0xAA / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();

    uint8_t px[4] = { 0, 0, 0, 0 };
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);

    glDeleteTextures(1, &tex);
    glDeleteFramebuffers(1, &fbo);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(ctx);

    if (px[0] != 0x22 || px[1] != 0x66 || px[2] != 0xAA || px[3] != 0xFF) {
        fprintf(stderr, "FAIL: glReadPixels got=(%02x,%02x,%02x,%02x) want=(22,66,aa,ff)\n",
                px[0], px[1], px[2], px[3]);
        return 1;
    }
    printf("PASS: OpenGL FBO clear + bit-exact readback verified\n");
    return 0;
}
