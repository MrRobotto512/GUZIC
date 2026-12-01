/* OpenGL, wherever it comes from: the ps5-opengl kit on the console, the
 * system's own on a PC. Both are used as OpenGL 3.3 core. With DT_GLES it is
 * OpenGL ES 3.0 instead, which is what Android has. */
#pragma once

#include "glsl.h"

#ifdef DT_GLES
#include <GLES3/gl3.h>
#else
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <GL/gl.h>
#include <GL/glext.h>
#endif
