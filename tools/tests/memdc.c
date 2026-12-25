/* Draws into bitmaps with OpenGL, as SOLIDWORKS does for picture exports and file previews: left half red, right half
 * blue, a green band on top. Every pixel is checked; the odd width gives a 24-bit row padding. Exit 0 = right.
 * Build: x86_64-w64-mingw32-gcc -O2 -s -o memdc.exe memdc.c -lopengl32 -lgdi32 */
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
static int test(int bpp, int w, int h)
{
    BITMAPINFO b = {{sizeof b.bmiHeader, w, h, 1, bpp, BI_RGB}};
    PIXELFORMATDESCRIPTOR f = {sizeof f, 1, PFD_DRAW_TO_BITMAP | PFD_SUPPORT_OPENGL, PFD_TYPE_RGBA, bpp};
    int x, y, bad = 0, row = (w * bpp / 8 + 3) & ~3;
    HDC dc = CreateCompatibleDC(0);
    BYTE *p;
    HGLRC gl;
    SelectObject(dc, CreateDIBSection(dc, &b, DIB_RGB_COLORS, (void **)&p, 0, 0));
    f.cDepthBits = 24;
    if (!SetPixelFormat(dc, ChoosePixelFormat(dc, &f), &f) || !(gl = wglCreateContext(dc)) || !wglMakeCurrent(dc, gl))
        return printf("%d bit: no context\n", bpp), 1;
    glViewport(0, 0, w, h);
    glEnable(GL_SCISSOR_TEST);
#define BOX(r, g, b, x, y, w, h) glScissor(x, y, w, h), glClearColor(r, g, b, 1), glClear(GL_COLOR_BUFFER_BIT)
    BOX(1, 0, 0, 0, 0, w / 2, h);
    BOX(0, 0, 1, w / 2, 0, w - w / 2, h);
    BOX(0, 1, 0, 0, h - 10, w, 10);
    glFinish();
    GdiFlush();
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {      /* bottom row first */
        BYTE *q = p + y * row + x * (bpp / 8);
        int top = y >= h - 10, left = x < w / 2;
        bad += q[0] != (top || left ? 0 : 255) || q[1] != (top ? 255 : 0) || q[2] != (!top && left ? 255 : 0);
    }
    printf("%d bit %dx%d on %s: %d of %d pixels wrong\n", bpp, w, h, (const char *)glGetString(GL_RENDERER), bad, w * h);
    wglMakeCurrent(0, 0);
    return bad != 0;
}
int main(void) { return test(32, 1693, 924) | test(24, 1693, 924) | test(24, 101, 924) | test(24, 1024, 700); }
