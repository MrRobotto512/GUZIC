/* Drawing through the graphics chip.
 *
 * GuZic's screens were written against SDL's 2D renderer, which on the PS5
 * draws in software. gx.c provides the same handful of calls on top of
 * OpenGL, and the names below send the app's existing drawing code there, so
 * the screens did not have to be rewritten. gx.c itself, which needs the
 * real SDL calls on a PC, sets GX_IMPLEMENTATION to opt out of the renaming.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include <SDL.h>

typedef struct GxTexture  GxTexture;
typedef struct GxRenderer GxRenderer;

/* Opens the screen (a window on a PC; `hidden` for tests) with a drawing
   area of w x h, whatever the real size. NULL if that fails. */
GxRenderer *gx_init(const char *title, int w, int h, bool windowed, bool hidden);
void        gx_shutdown(void);
void        gx_present(GxRenderer *r);
/* For code that uses OpenGL itself: after it, puts back what gx relies on. */
void        gx_restore(void);
/* Before drawing with a shader of one's own: sends what is waiting and aims
   OpenGL at this part of the drawing area. True if rows run bottom to top
   there (the screen), false if top to bottom (a picture). Call gx_restore
   afterwards. */
bool        gx_begin_custom(const SDL_Rect *where);
int         gx_stats(void); /* drawing commands sent since the last call */
/* A place in the window, as a mouse or a finger reports it, as a place in
   the drawing area. */
void        gx_point(int wx, int wy, int *x, int *y);
/* How many of the screen's dots one unit of the drawing area covers. */
float       gx_scale(void);
/* Builds a shader program; 0 and a message on failure. */
unsigned    gx_compile(const char *vs, const char *fs, char *err, size_t errn);
unsigned    gx_texture_id(GxTexture *t);      /* the OpenGL texture behind one */
void        gx_draw_gl_texture(unsigned gl_texture, const SDL_Rect *dst, bool flip_y);

GxTexture *gx_create_texture(GxRenderer *r, Uint32 format, int access, int w, int h);
GxTexture *gx_create_texture_from_surface(GxRenderer *r, SDL_Surface *s);
void       gx_destroy_texture(GxTexture *t);
int        gx_update_texture(GxTexture *t, const SDL_Rect *rect, const void *pixels, int pitch);
int        gx_set_texture_blend(GxTexture *t, SDL_BlendMode mode);
int        gx_set_texture_alpha(GxTexture *t, Uint8 alpha);
int        gx_copy(GxRenderer *r, GxTexture *t, const SDL_Rect *src, const SDL_Rect *dst);
int        gx_set_target(GxRenderer *r, GxTexture *t);
int        gx_set_color(GxRenderer *r, Uint8 red, Uint8 green, Uint8 blue, Uint8 alpha);
int        gx_set_blend(GxRenderer *r, SDL_BlendMode mode);
int        gx_fill_rect(GxRenderer *r, const SDL_Rect *rect);
int        gx_draw_line(GxRenderer *r, int x1, int y1, int x2, int y2);
int        gx_set_clip(GxRenderer *r, const SDL_Rect *rect);
int        gx_read_pixels(GxRenderer *r, const SDL_Rect *rect, Uint32 format, void *pixels, int pitch);

#ifndef GX_IMPLEMENTATION
#define SDL_Texture                  GxTexture
#define SDL_Renderer                 GxRenderer
#define SDL_CreateTexture            gx_create_texture
#define SDL_CreateTextureFromSurface gx_create_texture_from_surface
#define SDL_DestroyTexture           gx_destroy_texture
#define SDL_UpdateTexture            gx_update_texture
#define SDL_SetTextureBlendMode      gx_set_texture_blend
#define SDL_SetTextureAlphaMod       gx_set_texture_alpha
#define SDL_RenderCopy               gx_copy
#define SDL_SetRenderTarget          gx_set_target
#define SDL_SetRenderDrawColor       gx_set_color
#define SDL_SetRenderDrawBlendMode   gx_set_blend
#define SDL_RenderFillRect           gx_fill_rect
#define SDL_RenderDrawLine           gx_draw_line
#define SDL_RenderSetClipRect        gx_set_clip
#define SDL_RenderReadPixels         gx_read_pixels
#define SDL_RenderPresent            gx_present
#endif
