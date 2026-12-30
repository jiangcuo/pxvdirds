/*
Copyright 2018 Jay Sorg

Permission to use, copy, modify, distribute, and sell this software and its
documentation for any purpose is hereby granted without fee, provided that
the above copyright notice appear in all copies and that both that
copyright notice and this permission notice appear in supporting
documentation.

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
OPEN GROUP BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

dri3

*/

#if defined(HAVE_CONFIG_H)
#include "config_ac.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

/* this should be before all X11 .h files */
#include <xorg-server.h>
#include <xorgVersion.h>

/* all driver need this */
#include <xf86.h>
#include <xf86_OSproc.h>

#include <mipointer.h>
#include <fb.h>
#include <micmap.h>
#include <mi.h>
#include <randrstr.h>

#include <xf86Modes.h>

#include "rdp.h"
#include "rdpPri.h"

#include "xrdpdri3.h"

#include <glamor.h>
#include <dri3.h>

#include <gbm.h>
#include <drm_fourcc.h>
#include <epoxy/gl.h>
#include <epoxy/egl.h>

extern char g_drm_device[]; /* in xrdpdev.c */

#define LLOG_LEVEL 1
#define LLOGLN(_level, _args) \
  do \
  { \
    if (_level < LLOG_LEVEL) \
    { \
      ErrorF _args ; \
      ErrorF("\n"); \
    } \
  } \
  while (0)

/*****************************************************************************/
static PixmapPtr
rdpDri3PixmapFromFd(ScreenPtr screen, int fd,
                    CARD16 width, CARD16 height, CARD16 stride,
                    CARD8 depth, CARD8 bpp)
{
    PixmapPtr rv;

    LLOGLN(10, ("rdpDri3PixmapFromFd:"));
    rv = glamor_pixmap_from_fd(screen, fd, width, height, stride, depth, bpp);
    LLOGLN(10, ("rdpDri3PixmapFromFd: fd %d pixmap %p", fd, rv));
    return rv;
}

/*****************************************************************************/
static int
rdpDri3FdFromPixmap(ScreenPtr screen, PixmapPtr pixmap,
                    CARD16 *stride, CARD32 *size)
{
    int rv;

    LLOGLN(10, ("rdpDri3FdFromPixmap:"));
    rv = glamor_fd_from_pixmap(screen, pixmap, stride, size);
    LLOGLN(10, ("rdpDri3FdFromPixmap: fd %d pixmap %p", rv, pixmap));
    return rv;
}

/*****************************************************************************/
static int
rdpDri3OpenClient(ClientPtr client, ScreenPtr screen,
                  RRProviderPtr provider, int *pfd)
{
    int fd;

    LLOGLN(10, ("rdpDri3OpenClient:"));
    fd = open(g_drm_device, O_RDWR | O_CLOEXEC);
    LLOGLN(10, ("rdpDri3OpenClient: fd %d", fd));
    if (fd < 0)
    {
        return BadAlloc;
    }
    *pfd = fd;
    return Success;
}

/*
 * DRI3 1.2 through dma-buf EGLImages.
 *
 * glamor shares pixmaps with clients through EGL_KHR_image_pixmap. The NVIDIA
 * driver does not have that extension and needs explicit format modifiers, so
 * these functions import and export the dma-bufs themselves and hand glamor
 * plain textures. Drivers that have EGL_KHR_image_pixmap keep the DRI3 1.0
 * functions above.
 */
#define RDP_DRI3_MAX_MODIFIERS 64
#define RDP_DRI3_MAX_PLANES 4

/* a pixmap whose storage was moved into a GBM buffer shared with clients */
struct rdp_dri3_export
{
    int fd;
    uint32_t stride;
    uint32_t offset;
    uint64_t modifier;
};

int g_dri3_no_implicit_sync = 0;

static DevPrivateKeyRec g_dri3_export_key;
static DestroyPixmapProcPtr g_dri3_destroy_pixmap;
static struct gbm_device *g_dri3_gbm;

static const EGLint g_dri3_plane_attribs[RDP_DRI3_MAX_PLANES][5] =
{
    { EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE0_PITCH_EXT,
      EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT },
    { EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
      EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT },
    { EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT,
      EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT },
    { EGL_DMA_BUF_PLANE3_FD_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT,
      EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT }
};

/*****************************************************************************/
/* DRM format of a pixmap, 0 when it cannot be shared */
static uint32_t
rdpDri3Format(int depth, int bpp)
{
    if (depth == 32 && bpp == 32)
    {
        return DRM_FORMAT_ARGB8888;
    }
    if (depth == 24 && bpp == 32)
    {
        return DRM_FORMAT_XRGB8888;
    }
    if (depth == 30 && bpp == 32)
    {
        return DRM_FORMAT_XRGB2101010;
    }
    if (depth == 16 && bpp == 16)
    {
        return DRM_FORMAT_RGB565;
    }
    return 0;
}

/*****************************************************************************/
/* modifiers glamor can render to; needs glamor's context to be current */
static int
rdpDri3QueryModifiers(uint32_t format, uint64_t *modifiers)
{
    EGLuint64KHR all[RDP_DRI3_MAX_MODIFIERS];
    EGLBoolean external_only[RDP_DRI3_MAX_MODIFIERS];
    EGLint num = 0;
    int index;
    int count = 0;

    if (!eglQueryDmaBufModifiersEXT(eglGetCurrentDisplay(), format,
                                    RDP_DRI3_MAX_MODIFIERS, all, external_only, &num))
    {
        return 0;
    }
    for (index = 0; index < num; index++)
    {
        if (!external_only[index])
        {
            modifiers[count++] = all[index];
        }
    }
    return count;
}

/*****************************************************************************/
/* new texture on top of a dma-buf, 0 on failure; the texture keeps the buffer */
static GLuint
rdpDri3TextureFromFds(uint32_t format, int width, int height, int num_fds,
                      const int *fds, const CARD32 *strides,
                      const CARD32 *offsets, uint64_t modifier)
{
    EGLint attribs[7 + RDP_DRI3_MAX_PLANES * 10];
    EGLDisplay display = eglGetCurrentDisplay();
    EGLImageKHR image;
    GLuint texture = 0;
    GLenum error;
    int plane;
    int count = 0;

    attribs[count++] = EGL_WIDTH;
    attribs[count++] = width;
    attribs[count++] = EGL_HEIGHT;
    attribs[count++] = height;
    attribs[count++] = EGL_LINUX_DRM_FOURCC_EXT;
    attribs[count++] = format;
    for (plane = 0; plane < num_fds; plane++)
    {
        attribs[count++] = g_dri3_plane_attribs[plane][0];
        attribs[count++] = fds[plane];
        attribs[count++] = g_dri3_plane_attribs[plane][1];
        attribs[count++] = offsets[plane];
        attribs[count++] = g_dri3_plane_attribs[plane][2];
        attribs[count++] = strides[plane];
        if (modifier != DRM_FORMAT_MOD_INVALID)
        {
            attribs[count++] = g_dri3_plane_attribs[plane][3];
            attribs[count++] = (EGLint) (modifier & 0xffffffff);
            attribs[count++] = g_dri3_plane_attribs[plane][4];
            attribs[count++] = (EGLint) (modifier >> 32);
        }
    }
    attribs[count++] = EGL_NONE;
    image = eglCreateImageKHR(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attribs);
    if (image == EGL_NO_IMAGE_KHR)
    {
        LLOGLN(0, ("rdpDri3TextureFromFds: eglCreateImageKHR failed 0x%x format 0x%x "
               "%dx%d planes %d modifier 0x%llx", eglGetError(), format, width, height,
               num_fds, (unsigned long long) modifier));
        return 0;
    }
    while (glGetError() != GL_NO_ERROR)
    {
    }
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, image);
    error = glGetError();
    glBindTexture(GL_TEXTURE_2D, 0);
    eglDestroyImageKHR(display, image);
    if (error != GL_NO_ERROR)
    {
        LLOGLN(0, ("rdpDri3TextureFromFds: glEGLImageTargetTexture2DOES failed 0x%x "
               "modifier 0x%llx", error, (unsigned long long) modifier));
        glDeleteTextures(1, &texture);
        return 0;
    }
    return texture;
}

/*****************************************************************************/
/* make texture the storage of pixmap; deletes it on failure */
static Bool
rdpDri3SetPixmapTexture(PixmapPtr pixmap, GLuint texture)
{
    Bool done;

    /* glamor_set_pixmap_texture has no return value before Xorg 21, and
       glamor_get_pixmap_texture answers only for GLAMOR_TEXTURE_ONLY */
    glamor_set_pixmap_type(pixmap, GLAMOR_TEXTURE_ONLY);
    glamor_set_pixmap_texture(pixmap, texture);
    done = glamor_get_pixmap_texture(pixmap) == texture;
    glamor_set_pixmap_type(pixmap, GLAMOR_TEXTURE_DRM);
    if (!done)
    {
        glDeleteTextures(1, &texture);
    }
    return done;
}

/*****************************************************************************/
static PixmapPtr
rdpDri3PixmapFromFds(ScreenPtr screen, CARD8 num_fds, const int *fds,
                     CARD16 width, CARD16 height, const CARD32 *strides,
                     const CARD32 *offsets, CARD8 depth, CARD8 bpp,
                     CARD64 modifier)
{
    uint32_t format = rdpDri3Format(depth, bpp);
    PixmapPtr pixmap;
    GLuint texture;

    if (format == 0 || num_fds < 1 || num_fds > RDP_DRI3_MAX_PLANES)
    {
        return NULL;
    }
    glamor_block_handler(screen); /* makes glamor's context current */
    texture = rdpDri3TextureFromFds(format, width, height, num_fds, fds,
                                    strides, offsets, modifier);
    if (texture == 0)
    {
        return NULL;
    }
    pixmap = screen->CreatePixmap(screen, 0, 0, depth, 0);
    if (pixmap == NULL)
    {
        glDeleteTextures(1, &texture);
        return NULL;
    }
    screen->ModifyPixmapHeader(pixmap, width, height, 0, 0, strides[0], NULL);
    if (!rdpDri3SetPixmapTexture(pixmap, texture))
    {
        screen->DestroyPixmap(pixmap);
        return NULL;
    }
    return pixmap;
}

/*****************************************************************************/
static PixmapPtr
rdpDri3PixmapFromFdNoModifier(ScreenPtr screen, int fd,
                              CARD16 width, CARD16 height, CARD16 stride,
                              CARD8 depth, CARD8 bpp)
{
    CARD32 stride32 = stride;
    CARD32 offset = 0;

    return rdpDri3PixmapFromFds(screen, 1, &fd, width, height, &stride32,
                                &offset, depth, bpp, DRM_FORMAT_MOD_INVALID);
}

/*****************************************************************************/
/* move the pixmap into a new GBM buffer, keeping its content */
static struct rdp_dri3_export *
rdpDri3ExportPixmap(ScreenPtr screen, PixmapPtr pixmap)
{
    uint64_t modifiers[RDP_DRI3_MAX_MODIFIERS];
    int width = pixmap->drawable.width;
    int height = pixmap->drawable.height;
    uint32_t format = rdpDri3Format(pixmap->drawable.depth, pixmap->drawable.bitsPerPixel);
    struct rdp_dri3_export *export;
    struct gbm_bo *bo;
    PixmapPtr copy;
    GLuint texture;
    GCPtr gc;
    int count;

    if (format == 0)
    {
        return NULL;
    }
    glamor_block_handler(screen);
    count = rdpDri3QueryModifiers(format, modifiers);
    bo = (count > 0) ? gbm_bo_create_with_modifiers(g_dri3_gbm, width, height, format, modifiers, count) : NULL;
    if (bo == NULL)
    {
        LLOGLN(0, ("rdpDri3ExportPixmap: no GBM buffer for %dx%d format 0x%x", width, height, format));
        return NULL;
    }
    export = calloc(1, sizeof(*export));
    if (export == NULL)
    {
        gbm_bo_destroy(bo);
        return NULL;
    }
    export->fd = gbm_bo_get_fd(bo);
    export->stride = gbm_bo_get_stride(bo);
    export->offset = gbm_bo_get_offset(bo, 0);
    export->modifier = gbm_bo_get_modifier(bo);
    gbm_bo_destroy(bo); /* the dma-buf keeps the memory */
    if (export->fd < 0)
    {
        free(export);
        return NULL;
    }
    copy = rdpDri3PixmapFromFds(screen, 1, &export->fd, width, height, &export->stride,
                                &export->offset, pixmap->drawable.depth,
                                pixmap->drawable.bitsPerPixel, export->modifier);
    gc = GetScratchGC(pixmap->drawable.depth, screen);
    if (copy != NULL && gc != NULL)
    {
        ValidateGC(&copy->drawable, gc);
        gc->ops->CopyArea(&pixmap->drawable, &copy->drawable, gc, 0, 0, width, height, 0, 0);
        glamor_finish(screen);
        texture = rdpDri3TextureFromFds(format, width, height, 1, &export->fd,
                                        &export->stride, &export->offset, export->modifier);
        if (texture != 0 && rdpDri3SetPixmapTexture(pixmap, texture))
        {
            dixSetPrivate(&pixmap->devPrivates, &g_dri3_export_key, export);
        }
    }
    if (gc != NULL)
    {
        FreeScratchGC(gc);
    }
    if (copy != NULL)
    {
        screen->DestroyPixmap(copy);
    }
    if (dixLookupPrivate(&pixmap->devPrivates, &g_dri3_export_key) == NULL)
    {
        close(export->fd);
        free(export);
        return NULL;
    }
    return export;
}

/*****************************************************************************/
static int
rdpDri3FdsFromPixmap(ScreenPtr screen, PixmapPtr pixmap, int *fds,
                     uint32_t *strides, uint32_t *offsets, uint64_t *modifier)
{
    struct rdp_dri3_export *export;

    export = dixLookupPrivate(&pixmap->devPrivates, &g_dri3_export_key);
    if (export == NULL)
    {
        export = rdpDri3ExportPixmap(screen, pixmap);
    }
    if (export == NULL)
    {
        return 0;
    }
    fds[0] = fcntl(export->fd, F_DUPFD_CLOEXEC, 3);
    if (fds[0] < 0)
    {
        return 0;
    }
    strides[0] = export->stride;
    offsets[0] = export->offset;
    *modifier = export->modifier;
    glamor_finish(screen); /* the driver has no implicit sync */
    return 1;
}

/*****************************************************************************/
static int
rdpDri3FdFromPixmapNoModifier(ScreenPtr screen, PixmapPtr pixmap,
                              CARD16 *stride, CARD32 *size)
{
    uint32_t stride32;
    uint32_t offset;
    uint64_t modifier;
    int fd;

    if (rdpDri3FdsFromPixmap(screen, pixmap, &fd, &stride32, &offset, &modifier) != 1)
    {
        return -1;
    }
    *stride = stride32;
    *size = stride32 * pixmap->drawable.height;
    return fd;
}

/*****************************************************************************/
static int
rdpDri3GetFormats(ScreenPtr screen, CARD32 *num_formats, CARD32 **formats)
{
    static const CARD32 supported[] =
    {
        DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB2101010, DRM_FORMAT_RGB565
    };

    *num_formats = 0;
    *formats = malloc(sizeof(supported)); /* freed by the server */
    if (*formats == NULL)
    {
        return FALSE;
    }
    memcpy(*formats, supported, sizeof(supported));
    *num_formats = sizeof(supported) / sizeof(supported[0]);
    return TRUE;
}

/*****************************************************************************/
static int
rdpDri3GetModifiers(ScreenPtr screen, uint32_t format, uint32_t *num_modifiers,
                    uint64_t **modifiers)
{
    *num_modifiers = 0;
    *modifiers = calloc(RDP_DRI3_MAX_MODIFIERS, sizeof(uint64_t)); /* freed by the server */
    if (*modifiers == NULL)
    {
        return FALSE;
    }
    glamor_block_handler(screen);
    *num_modifiers = rdpDri3QueryModifiers(format, *modifiers);
    return TRUE;
}

/*****************************************************************************/
/* windows are never scanned out, so they have no preferred modifiers */
static int
rdpDri3GetDrawableModifiers(DrawablePtr draw, uint32_t format,
                            uint32_t *num_modifiers, uint64_t **modifiers)
{
    *num_modifiers = 0;
    *modifiers = NULL;
    return TRUE;
}

/*****************************************************************************/
static Bool
rdpDri3DestroyPixmap(PixmapPtr pixmap)
{
    ScreenPtr screen = pixmap->drawable.pScreen;
    struct rdp_dri3_export *export;
    Bool rv;

    if (pixmap->refcnt == 1)
    {
        export = dixLookupPrivate(&pixmap->devPrivates, &g_dri3_export_key);
        if (export != NULL)
        {
            dixSetPrivate(&pixmap->devPrivates, &g_dri3_export_key, NULL);
            close(export->fd);
            free(export);
        }
    }
    screen->DestroyPixmap = g_dri3_destroy_pixmap;
    rv = screen->DestroyPixmap(pixmap);
    g_dri3_destroy_pixmap = screen->DestroyPixmap;
    screen->DestroyPixmap = rdpDri3DestroyPixmap;
    return rv;
}

/*****************************************************************************/
/* switch to DRI3 1.2 when glamor cannot share pixmaps on this driver */
static int
rdpDri3InitModifiers(ScreenPtr pScreen, dri3_screen_info_ptr info)
{
    EGLDisplay display;
    int fd;

    glamor_block_handler(pScreen);
    display = eglGetCurrentDisplay();
    if (display == EGL_NO_DISPLAY ||
        epoxy_has_egl_extension(display, "EGL_KHR_image_pixmap") ||
        !epoxy_has_egl_extension(display, "EGL_EXT_image_dma_buf_import_modifiers"))
    {
        return 0;
    }
    fd = open(g_drm_device, O_RDWR | O_CLOEXEC);
    g_dri3_gbm = (fd < 0) ? NULL : gbm_create_device(fd);
    if (g_dri3_gbm == NULL)
    {
        LLOGLN(0, ("rdpDri3InitModifiers: gbm_create_device failed for %s", g_drm_device));
        if (fd >= 0)
        {
            close(fd);
        }
        return 1;
    }
    if (!dixRegisterPrivateKey(&g_dri3_export_key, PRIVATE_PIXMAP, 0))
    {
        return 1;
    }
    g_dri3_destroy_pixmap = pScreen->DestroyPixmap;
    pScreen->DestroyPixmap = rdpDri3DestroyPixmap;
    g_dri3_no_implicit_sync = 1;
    info->version = 2;
    info->pixmap_from_fd = rdpDri3PixmapFromFdNoModifier;
    info->fd_from_pixmap = rdpDri3FdFromPixmapNoModifier;
    info->pixmap_from_fds = rdpDri3PixmapFromFds;
    info->fds_from_pixmap = rdpDri3FdsFromPixmap;
    info->get_formats = rdpDri3GetFormats;
    info->get_modifiers = rdpDri3GetModifiers;
    info->get_drawable_modifiers = rdpDri3GetDrawableModifiers;
    LLOGLN(0, ("rdpDri3InitModifiers: DRI3 1.2 with format modifiers"));
    return 0;
}

/*****************************************************************************/
int
rdpDri3Init(ScreenPtr pScreen)
{
    static dri3_screen_info_rec rdp_dri3_info;

    memset(&rdp_dri3_info, 0, sizeof(rdp_dri3_info));
    rdp_dri3_info.version = 1;
    rdp_dri3_info.pixmap_from_fd = rdpDri3PixmapFromFd;
    rdp_dri3_info.fd_from_pixmap = rdpDri3FdFromPixmap;
    rdp_dri3_info.open_client = rdpDri3OpenClient;
    if (rdpDri3InitModifiers(pScreen, &rdp_dri3_info) != 0)
    {
        return 1;
    }
    if (!dri3_screen_init(pScreen, &rdp_dri3_info))
    {
        LLOGLN(0, ("rdpScreenInit: dri3_screen_init failed"));
        return 1;
    }
    return 0;
}
