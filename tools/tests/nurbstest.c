/* nurbstest: draws one spline the way SOLIDWORKS does (gluNurbsCurve) and looks for it in the picture.
 * With Wine's own glu32 it ends in "Assertion failed! dlls/glu32/glu.c". Prints which glu32.dll it got.
 * Exit code 0: the curve is where it should be. */
#include <windows.h>
#include <stdio.h>
#include <GL/gl.h>
#include <GL/glu.h>

#define N 200
static BYTE px[N][N][3];

static int lit(double x, double y) /* anything drawn within 2 pixels of (x, y), both 0..1? */
{
    int cx = x * N, cy = y * N, i, j;
    for (j = max(cy - 2, 0); j <= min(cy + 2, N - 1); j++)
        for (i = max(cx - 2, 0); i <= min(cx + 2, N - 1); i++)
            if (px[j][i][0] > 128) return 1;
    return 0;
}

int main(void)
{
    PIXELFORMATDESCRIPTOR pfd = { sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 24 };
    GLfloat knots[8] = { 0, 0, 0, 0, 1, 1, 1, 1 }, tol = 0;
    GLfloat p[4][3] = { { .1f, .1f, 0 }, { .3f, .9f, 0 }, { .7f, .1f, 0 }, { .9f, .9f, 0 } };
    HWND wnd = CreateWindowA("static", "nurbstest", WS_POPUP | WS_VISIBLE, 0, 0, N, N, 0, 0, 0, 0);
    HDC dc = GetDC(wnd);
    char dll[MAX_PATH] = "";
    GLUnurbs *nurbs;
    int i, hits = 0;

    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    if (!wglMakeCurrent(dc, wglCreateContext(dc))) { printf("no OpenGL context\n"); return 2; }
    GetModuleFileNameA(GetModuleHandleA("glu32.dll"), dll, sizeof(dll));
    printf("%s, %s\n", dll, (const char *)gluGetString(GLU_VERSION));
    fflush(stdout);

    glViewport(0, 0, N, N);
    glMatrixMode(GL_PROJECTION);
    gluOrtho2D(0, 1, 0, 1);
    glMatrixMode(GL_MODELVIEW);
    glClear(GL_COLOR_BUFFER_BIT);
    nurbs = gluNewNurbsRenderer();
    gluNurbsProperty(nurbs, GLU_SAMPLING_TOLERANCE, 5);
    gluGetNurbsProperty(nurbs, GLU_SAMPLING_TOLERANCE, &tol);
    gluBeginCurve(nurbs);
    gluNurbsCurve(nurbs, 8, knots, 3, p[0], 4, GL_MAP1_VERTEX_3);
    gluEndCurve(nurbs);
    gluDeleteNurbsRenderer(nurbs);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, N, N, GL_RGB, GL_UNSIGNED_BYTE, px);

    for (i = 0; i <= 20; i++)
    {
        double t = i / 20.0, s = 1 - t, b[4] = { s * s * s, 3 * s * s * t, 3 * s * t * t, t * t * t };
        hits += lit(b[0] * p[0][0] + b[1] * p[1][0] + b[2] * p[2][0] + b[3] * p[3][0],
                    b[0] * p[0][1] + b[1] * p[1][1] + b[2] * p[2][1] + b[3] * p[3][1]);
    }
    printf("%d of 21 points on the curve drawn, tolerance %g, gl error %x\n", hits, tol, glGetError());
    return hits == 21 && tol == 5 && !lit(.5, .9) ? 0 : 1;
}
