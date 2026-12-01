/* How every shader in the app begins: OpenGL 3.3 on the console and on a PC,
 * OpenGL ES 3.0 (DT_GLES) on phones and tablets, which wants to be told how
 * exact its numbers should be. The shaders themselves suit both. */
#pragma once

#ifdef DT_GLES
#define GLSL_HEAD "#version 300 es\nprecision highp float;\nprecision highp int;\n" \
                  "precision highp sampler2D;\nprecision highp sampler3D;\n"
#else
#define GLSL_HEAD "#version 330 core\n"
#endif
