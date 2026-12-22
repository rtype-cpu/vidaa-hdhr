/* SPDX-License-Identifier: MIT
 * Clean-room minimal DirectFB 1.6/1.7 C ABI declarations for ARMv7 VIDAA TVs.
 *
 * Declares only the DirectFB struct layouts, enum constants, and vtable call
 * slots actually invoked by alvidaa's DirectFB launcher. Verified against the
 * ARMv7 TV runtime ABI (sizeof/offsetof + bit-identical codegen check against
 * vendor headers when present).
 */
#ifndef ALVIDAA_DFB_ABI_DIRECTFB_H
#define ALVIDAA_DFB_ABI_DIRECTFB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;

typedef enum {
    DFB_OK          = 0x00000000,
    DFB_FAILURE     = 0x192fa3a9,
    DFB_INVARG      = 0x192fa3b1,
    DFB_BUFFEREMPTY = 0x192fa3b5
} DFBResult;

typedef enum {
    DFB_FALSE = 0,
    DFB_TRUE  = 1
} DFBBoolean;

typedef unsigned int DFBDisplayLayerID;
#define DLID_PRIMARY ((DFBDisplayLayerID)0)

typedef enum {
    DFEC_NONE   = 0x00000000,
    DFEC_INPUT  = 0x00000001,
    DFEC_WINDOW = 0x00000002
} DFBEventClass;

typedef enum {
    DICAPS_KEYS = 0x00000001
} DFBInputDeviceCapabilities;

typedef enum {
    DIEF_NONE      = 0x00000000,
    DIEF_KEYCODE   = 0x00000008,
    DIEF_KEYID     = 0x00000010,
    DIEF_KEYSYMBOL = 0x00000020,
    DIEF_REPEAT    = 0x00000400
} DFBInputEventFlags;

typedef enum {
    DIET_UNKNOWN    = 0x00000000,
    DIET_KEYPRESS   = 0x00000001,
    DIET_KEYRELEASE = 0x00000002
} DFBInputEventType;

typedef enum {
    DWET_NONE      = 0x00000000,
    DWET_CLOSE     = 0x00000004,
    DWET_DESTROYED = 0x00000008,
    DWET_LOSTFOCUS = 0x00000020,
    DWET_KEYDOWN   = 0x00000100,
    DWET_KEYUP     = 0x00000200
} DFBWindowEventType;

typedef enum {
    DWDESC_WIDTH       = 0x00000002,
    DWDESC_HEIGHT      = 0x00000004,
    DWDESC_PIXELFORMAT = 0x00000008,
    DWDESC_POSX        = 0x00000010,
    DWDESC_POSY        = 0x00000020,
    DWDESC_OPTIONS     = 0x00000100
} DFBWindowDescriptionFlags;

typedef enum {
    DWCAPS_ALPHACHANNEL = 0x00000001
} DFBWindowCapabilities;

typedef enum {
    DWOP_NONE         = 0x00000000,
    DWOP_ALPHACHANNEL = 0x00000002,
    DWOP_GHOST        = 0x00001000
} DFBWindowOptions;

typedef enum {
    DSPF_UNKNOWN = 0x00000000,
    DSPF_ARGB    = 0x00418c04
} DFBSurfacePixelFormat;

typedef enum {
    DSDRAW_NOFX = 0x00000000
} DFBSurfaceDrawingFlags;

typedef enum {
    DSFLIP_WAITFORSYNC = 0x00000005
} DFBSurfaceFlipFlags;

typedef enum {
    DSLF_WRITE = 0x00000002
} DFBSurfaceLockFlags;

typedef enum {
    DIKI_UNKNOWN = 0x00000000
} DFBInputDeviceKeyIdentifier;

typedef enum {
    DIKS_BACKSPACE    = 0x00000008,
    DIKS_ENTER        = 0x0000000d,
    DIKS_ESCAPE       = 0x0000001b,
    DIKS_CURSOR_LEFT  = 0x0000f000,
    DIKS_CURSOR_RIGHT = 0x0000f001,
    DIKS_CURSOR_UP    = 0x0000f002,
    DIKS_CURSOR_DOWN  = 0x0000f003,
    DIKS_HOME         = 0x0000f005,
    DIKS_OK           = 0x0000f00b,
    DIKS_SELECT       = 0x0000f00c,
    DIKS_MENU         = 0x0000f012,
    DIKS_BACK         = 0x0000f048,
    DIKS_VOLUME_UP    = 0x0000f04c,
    DIKS_VOLUME_DOWN  = 0x0000f04d,
    DIKS_MUTE         = 0x0000f04e,
    DIKS_EXIT         = 0x0000f062,
    DIKS_SETUP        = 0x0000f063,
    DIKS_SOURCE       = 0x0000f068,
    DIKS_PICTURE      = 0x0000f06f,
    DIKS_SOUND        = 0x0000f0be
} DFBInputDeviceKeySymbol;

typedef struct {
    int x;
    int y;
    int w;
    int h;
} DFBRectangle;

typedef struct {
    int x1;
    int y1;
    int x2;
    int y2;
} DFBRegion;

typedef struct {
    DFBWindowDescriptionFlags flags;
    unsigned int              caps;
    int                       width;
    int                       height;
    DFBSurfacePixelFormat     pixelformat;
    int                       posx;
    int                       posy;
    unsigned int              surface_caps;
    unsigned int              _pad_8;
    DFBWindowOptions          options;
    unsigned int              _pad_tail[5];
} DFBWindowDescription;

typedef struct {
    DFBEventClass               clazz;
    DFBInputEventType           type;
    unsigned int                device_id;
    DFBInputEventFlags          flags;
    int32_t                     timestamp_sec;
    int32_t                     timestamp_usec;
    int                         key_code;
    DFBInputDeviceKeyIdentifier key_id;
    DFBInputDeviceKeySymbol     key_symbol;
    uint32_t                    _pad_tail[10];
} DFBInputEvent;

typedef struct {
    DFBEventClass               clazz;
    DFBWindowEventType          type;
    uint32_t                    _pad_2;
    unsigned int                window_id;
    uint32_t                    _pad_4_10[7];
    int                         key_code;
    DFBInputDeviceKeyIdentifier key_id;
    DFBInputDeviceKeySymbol     key_symbol;
    uint32_t                    _pad_tail[7];
} DFBWindowEvent;

typedef union {
    DFBEventClass  clazz;
    DFBInputEvent  input;
    DFBWindowEvent window;
    uint8_t        _raw[84];
} DFBEvent;

typedef struct _IDirectFB             IDirectFB;
typedef struct _IDirectFBDisplayLayer IDirectFBDisplayLayer;
typedef struct _IDirectFBWindow       IDirectFBWindow;
typedef struct _IDirectFBSurface      IDirectFBSurface;
typedef struct _IDirectFBEventBuffer  IDirectFBEventBuffer;

struct _IDirectFB {
    void     *_pad0[4];
    DFBResult (*Release)(IDirectFB *thiz);
    void     *_pad1[9];
    DFBResult (*GetDisplayLayer)(IDirectFB *thiz, DFBDisplayLayerID layer_id, IDirectFBDisplayLayer **ret_interface);
    void     *_pad2[3];
    DFBResult (*CreateInputEventBuffer)(IDirectFB *thiz, DFBInputDeviceCapabilities caps, DFBBoolean global, IDirectFBEventBuffer **ret_buffer);
};

struct _IDirectFBDisplayLayer {
    void     *_pad0[4];
    DFBResult (*Release)(IDirectFBDisplayLayer *thiz);
    void     *_pad1[28];
    DFBResult (*CreateWindow)(IDirectFBDisplayLayer *thiz, const DFBWindowDescription *desc, IDirectFBWindow **ret_window);
};

struct _IDirectFBWindow {
    void     *_pad0[4];
    DFBResult (*Release)(IDirectFBWindow *thiz);
    void     *_pad1[4];
    DFBResult (*Destroy)(IDirectFBWindow *thiz);
    DFBResult (*GetSurface)(IDirectFBWindow *thiz, IDirectFBSurface **ret_surface);
    void     *_pad2;
    DFBResult (*CreateEventBuffer)(IDirectFBWindow *thiz, IDirectFBEventBuffer **ret_buffer);
    void     *_pad3[4];
    DFBResult (*SetOptions)(IDirectFBWindow *thiz, DFBWindowOptions options);
    void     *_pad4[4];
    DFBResult (*SetOpacity)(IDirectFBWindow *thiz, u8 opacity);
    void     *_pad5;
    DFBResult (*GetOpacity)(IDirectFBWindow *thiz, u8 *ret_opacity);
    void     *_pad6[14];
    DFBResult (*RequestFocus)(IDirectFBWindow *thiz);
};

struct _IDirectFBSurface {
    void     *_pad0[4];
    DFBResult (*Release)(IDirectFBSurface *thiz);
    void     *_pad1[2];
    DFBResult (*GetSize)(IDirectFBSurface *thiz, int *ret_width, int *ret_height);
    void     *_pad2;
    DFBResult (*GetPixelFormat)(IDirectFBSurface *thiz, DFBSurfacePixelFormat *ret_format);
    void     *_pad3[6];
    DFBResult (*Lock)(IDirectFBSurface *thiz, DFBSurfaceLockFlags flags, void **ret_ptr, int *ret_pitch);
    void     *_pad4;
    DFBResult (*Unlock)(IDirectFBSurface *thiz);
    DFBResult (*Flip)(IDirectFBSurface *thiz, const DFBRegion *region, DFBSurfaceFlipFlags flags);
    void     *_pad5[2];
    DFBResult (*Clear)(IDirectFBSurface *thiz, u8 r, u8 g, u8 b, u8 a);
    void     *_pad6[2];
    DFBResult (*SetColor)(IDirectFBSurface *thiz, u8 r, u8 g, u8 b, u8 a);
    void     *_pad7[14];
    DFBResult (*SetDrawingFlags)(IDirectFBSurface *thiz, DFBSurfaceDrawingFlags flags);
    DFBResult (*FillRectangle)(IDirectFBSurface *thiz, int x, int y, int w, int h);
    void     *_pad8[4];
    DFBResult (*FillRectangles)(IDirectFBSurface *thiz, const DFBRectangle *rects, unsigned int num);
};

struct _IDirectFBEventBuffer {
    void     *_pad0[4];
    DFBResult (*Release)(IDirectFBEventBuffer *thiz);
    void     *_pad1[3];
    DFBResult (*GetEvent)(IDirectFBEventBuffer *thiz, DFBEvent *event);
};

#ifdef __cplusplus
}
#endif

#endif /* ALVIDAA_DFB_ABI_DIRECTFB_H */
