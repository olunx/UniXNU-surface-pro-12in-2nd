/* SPDX-License-Identifier: GPL-2.0-only */
/* The cameras of the Surface Pro 12-inch 2nd Edition, the part without the kernel around it (tests/surface-camera.c runs it against a model).
 * Register use after Linux: camcc-glymur.c, camss-csid-680.c, camss-vfe-680.c, camss-tpg-gen1.c, phy-qcom-mipi-csi2-3ph-dphy.c, i2c-qcom-cci.c,
 * ov02c10.c, ov13b10.c (all GPL-2.0), hence this file's licence. The way of a picture:
 *
 *     sensor -> link receiver (CSIPHY) -> decoder (CSID 0) -> writer (IFE 0, raw path 0) -> memory
 *     test picture generator (TPG 0) --^
 *
 * Only decoder 0 and writer 0 are touched: on another machine with this chip the rest is not free for use without the secure world. */
#ifndef SURFACE_CAMERA_H
#define SURFACE_CAMERA_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Physical addresses (Linux glymur.dtsi and its camera series; the firmware's own tables name the same for CCI, CSIPHY and the generators). */
#define CAM_AT_CLOCKS 0x0ade0000u
#define CAM_AT_GCC 0x00100000u
#define CAM_AT_CCI(n) (0x0ac15000u + 0x1000u * (n))
#define CAM_AT_WRITER 0x0ac62000u
#define CAM_AT_WRAPPER 0x0acb6000u
#define CAM_AT_DECODER 0x0acb7000u
#define CAM_AT_LINK(n) (0x0ace4000u + 0x2000u * (n))            /* 0, 1 and 4 exist; the firmware lists 0 and 4 for this chip */
#define CAM_AT_GENERATOR 0x0acf6000u
#define CAM_AT_PINS 0x0f100000u
#define CAM_AT_IOMMU 0x15000000u
#define CAM_STREAM 0x800u                                        /* the camera block's streams at the I/O memory unit, bit 5 ignored */
#define CAM_STREAM_IGNORE 0x20u
/* Memory below 4 GiB for the pictures: the region the chip's memory map keeps for the camera processor's firmware, which this port never
 * loads. The writer takes 32-bit addresses and the kernel's memory lies above 4 GiB. */
#define CAM_MEMORY 0x91a00000u
#define CAM_MEMORY_BYTES 0x800000u
#define CAM_SLOTS 3u

enum {
    CAM_OK = 0,
    CAM_CLOCK_BLOCK = -1,        /* the clock block does not answer */
    CAM_PLL = -2,                /* a clock generator does not lock */
    CAM_DOMAIN = -3,             /* a power domain does not come up */
    CAM_SOURCE = -4,             /* a clock source does not take its setting */
    CAM_BRANCH = -5,             /* a clock does not run */
    CAM_RESET = -6,              /* the decoder does not finish its reset */
    CAM_IOMMU = -7,              /* no way through the I/O memory unit */
    CAM_ARGUMENT = -8,
    CAM_BUS = -9,                /* the sensor bus: controller silent */
    CAM_NO_ANSWER = -10,         /* the sensor bus: nobody at that address */
    CAM_WRONG_SENSOR = -11,
    CAM_NO_WIRING = -12,         /* the board's wiring for this camera is not known: nothing is powered */
    CAM_POWER = -13,
};

struct cam_io {
    uint32_t (*rd)(void *, uint32_t physical);
    void (*wr)(void *, uint32_t physical, uint32_t value);
    void (*wait_us)(void *, uint32_t us);
    int (*rail)(void *, const char *name, unsigned millivolt, int on);   /* a supply rail; 0: done */
    void *context;
    uint32_t failed_at;                                                  /* the offset or address of the step that failed */
};

struct cam_picture { uint32_t width, height, stride, bytes; };
struct cam_picture cam_picture_of(uint32_t width, uint32_t height);      /* 10-bit raw as it comes over the link: four pixels in five bytes */

/* The block's power and clocks. cam_down() leaves what the firmware had on as it was. */
int cam_up(struct cam_io *, uint32_t *had);
void cam_down(struct cam_io *, uint32_t had);
/* The camera's streams pass the I/O memory unit untranslated. CAM_OK also when such an entry is there already. */
int cam_open_iommu(struct cam_io *, uint32_t *place);

struct cam_run {
    struct cam_picture picture;
    uint32_t slot[CAM_SLOTS];                                            /* physical addresses */
    unsigned queued[2], waiting;                                         /* slots the writer has, oldest first, and the one it has not */
    uint32_t update;                                                     /* register updates asked for and not yet taken */
    uint32_t frames, starts, link_errors, violations;
};
enum { CAM_FROM_LINK = 0, CAM_FROM_GENERATOR = 1 };
int cam_receive(struct cam_io *, struct cam_run *, int from, unsigned link, unsigned lanes);
/* Look once. The slot of a finished picture, or -1. It stays untouched until the next picture is finished. */
int cam_poll(struct cam_io *, struct cam_run *);
void cam_receive_stop(struct cam_io *);

int cam_generator_start(struct cam_io *, const struct cam_picture *, unsigned lanes, uint32_t *version);
void cam_generator_stop(struct cam_io *);

int cam_link_start(struct cam_io *, unsigned link, unsigned lanes, uint64_t link_hz, uint32_t *version);
void cam_link_stop(struct cam_io *, unsigned link);

/* The sensor bus: controller 0 or 1, each with two masters. */
int cam_bus_start(struct cam_io *, unsigned bus);
int cam_bus_read(struct cam_io *, unsigned bus, unsigned master, uint8_t address, uint16_t at, uint8_t *to, unsigned bytes);      /* 1 to 4 bytes */
int cam_bus_write(struct cam_io *, unsigned bus, unsigned master, uint8_t address, uint16_t at, uint32_t value, unsigned bytes);  /* 1 to 4, highest first */

/* How a camera is connected on this board. Everything here is the board's: it is in no table of the firmware, and a wrong rail or voltage
 * can destroy a sensor. known stays 0 until it is read from the machine's own drivers; with 0 nothing is powered. */
struct cam_wiring {
    int known;
    struct { const char *name; unsigned millivolt; } rail[7];            /* in the order they go on, the link receiver's own two (0.9 and 1.2 V) first; a null name ends the list */
    unsigned reset_pin, light_pin;                                       /* pins of the chip; light_pin: the indicator, 0 when the sensor's rail feeds it */
    unsigned bus, master, address, clock, link, lanes;                   /* clock: MCLK number */
};
enum { CAM_FRONT = 0, CAM_REAR = 1, CAM_COUNT = 2 };
struct cam_sensor {
    const char *name;
    uint32_t id, width, height, frame_lines;
    uint64_t link_hz;
};
extern const struct cam_sensor cam_sensors[CAM_COUNT];
int cam_sensor_on(struct cam_io *, unsigned which, const struct cam_wiring *);   /* powered, clocked, out of reset and recognised */
int cam_sensor_start(struct cam_io *, unsigned which, const struct cam_wiring *);
int cam_sensor_light(struct cam_io *, unsigned which, const struct cam_wiring *, uint32_t lines, uint32_t gain16);   /* exposure in lines; gain in sixteenths */
void cam_sensor_off(struct cam_io *, unsigned which, const struct cam_wiring *);

/* What is in a picture, for the log: numbers only. */
struct cam_sight { uint32_t untouched, levels, steps, lowest, highest; };
struct cam_sight cam_sight_of(const volatile uint8_t *, const struct cam_picture *, uint8_t fill);

#ifdef __cplusplus
}
#endif
#endif
