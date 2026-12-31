/* gluErrorUnicodeStringEXT: the one function Windows' glu32.dll has and Mesa's GLU (see build-pe.sh) does not. */
#include <windows.h>
#include <GL/gl.h>

const GLubyte *APIENTRY gluErrorString(GLenum err);

const wchar_t *APIENTRY gluErrorUnicodeStringEXT(GLenum err)
{
    static __thread wchar_t text[80];
    const char *s = (const char *)gluErrorString(err);

    if (!s || !MultiByteToWideChar(CP_ACP, 0, s, -1, text, ARRAYSIZE(text))) return NULL;
    return text;
}
