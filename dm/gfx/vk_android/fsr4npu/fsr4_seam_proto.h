// FSR 4.1 Lite frame flags and image descriptors.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Frame flags
#define WLFSR4_FLAG_RESET           (1u << 0)
#define WLFSR4_FLAG_HDR             (1u << 1)
#define WLFSR4_FLAG_DEPTH_INVERTED  (1u << 3)
#define WLFSR4_FLAG_DISPLAY_RES_MV  (1u << 4)
#define WLFSR4_FLAG_MV_JITTERED     (1u << 6)
#define WLFSR4_FLAG_AUTO_EXPOSURE   (1u << 7)

typedef struct WlFsr4ImageRef {
    uint64_t vk_image;      /* non-dispatchable VkImage handle */
    uint64_t vk_view;       /* optional VkImageView handle (0 = layer creates its own view) */
    uint32_t vk_format;     /* VkFormat */
    uint32_t vk_layout;     /* VkImageLayout at dispatch entry & expected at exit */
    uint32_t width;
    uint32_t height;
    uint32_t aspect;        /* VkImageAspectFlags (0 = auto color/depth) */
    uint16_t subrect_x;     /* optional subrect origin X (pixels, e.g. RDR2 DLSS subrect) */
    uint16_t subrect_y;     /* optional subrect origin Y (pixels) */
} WlFsr4ImageRef;           /* 40 bytes */

typedef struct WlFsr4FrameDesc {
    uint64_t seq;
    uint64_t reserved_handle;
    WlFsr4ImageRef color;
    WlFsr4ImageRef depth;
    WlFsr4ImageRef motion;
    WlFsr4ImageRef output;
    uint32_t render_w;
    uint32_t render_h;
    uint32_t output_w;
    uint32_t output_h;
    float jitter_x;
    float jitter_y;
    float mv_scale_x;
    float mv_scale_y;
    float pre_exposure;
    float sharpness;
    float frame_time_ms;
    float camera_near;
    float camera_far;
    float camera_fov_y;
    uint32_t flags;
    uint32_t api_source;
    uint32_t preset_hint;
    uint32_t quality_mode;  /* WLFSR4_QUALITY_* */
    uint32_t pad[2];
    WlFsr4ImageRef reactive; /* optional reactive / DLSS BiasCurrentColorMask */
    WlFsr4ImageRef exposure; /* optional 1x1 ExposureTexture */
} WlFsr4FrameDesc;          /* 336 bytes */

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(WlFsr4ImageRef) == 40, "WlFsr4ImageRef size");
_Static_assert(sizeof(WlFsr4FrameDesc) == 336, "WlFsr4FrameDesc size");
#endif

#ifdef __cplusplus
}
#endif
