#include <errno.h>
#include <fcntl.h>
#ifdef __linux__
#include <linux/fb.h>
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

namespace {

constexpr uint8_t kBackgroundR = 18;
constexpr uint8_t kBackgroundG = 18;
constexpr uint8_t kBackgroundB = 24;
constexpr uint8_t kHeartR = 255;
constexpr uint8_t kHeartG = 64;
constexpr uint8_t kHeartB = 96;
const char* kBacklightPaths[] = {
    "/sys/class/leds/lcd-backlight/brightness",
    "/sys/class/backlight/panel0-backlight/brightness",
    "/sys/class/backlight/backlight/brightness",
    nullptr,
};

void fail(const char* message) {
    fprintf(stderr, "color: %s: %s\n", message, strerror(errno));
}

bool write_text_file(const char* path, const char* value) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    const size_t len = strlen(value);
    const ssize_t written = write(fd, value, len);
    close(fd);
    return written == static_cast<ssize_t>(len);
}

bool read_text_file(const char* path, char* value, size_t capacity) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    const ssize_t count = read(fd, value, capacity - 1);
    close(fd);
    if (count <= 0) {
        return false;
    }
    value[count] = '\0';
    return true;
}

bool wake_backlight() {
    bool updated = false;
    for (size_t i = 0; kBacklightPaths[i] != nullptr; ++i) {
        char max_path[256];
        char brightness[32] = "255";
        const int length = snprintf(max_path,
                                    sizeof(max_path),
                                    "%.*smax_brightness",
                                    static_cast<int>(strlen(kBacklightPaths[i]) - strlen("brightness")),
                                    kBacklightPaths[i]);
        if (length > 0 && static_cast<size_t>(length) < sizeof(max_path)) {
            read_text_file(max_path, brightness, sizeof(brightness));
        }
        if (write_text_file(kBacklightPaths[i], brightness)) {
            fprintf(stderr, "color: backlight %s <- %s", kBacklightPaths[i], brightness);
            if (strchr(brightness, '\n') == nullptr) {
                fputc('\n', stderr);
            }
            updated = true;
        }
    }
    return updated;
}

uint32_t scale_channel(uint8_t value, const fb_bitfield& field) {
    if (field.length == 0) {
        return 0;
    }
    const uint64_t maximum = (field.length >= 32)
                                 ? 0xffffffffULL
                                 : ((1ULL << field.length) - 1ULL);
    return static_cast<uint32_t>((static_cast<uint64_t>(value) * maximum + 127ULL) / 255ULL)
           << field.offset;
}

uint32_t pack_pixel(const fb_var_screeninfo& var, uint8_t r, uint8_t g, uint8_t b) {
    uint32_t pixel = scale_channel(r, var.red) |
                     scale_channel(g, var.green) |
                     scale_channel(b, var.blue);
    if (var.transp.length != 0) {
        const uint32_t alpha = (var.transp.length >= 32)
                                   ? 0xffffffffU
                                   : static_cast<uint32_t>((1ULL << var.transp.length) - 1ULL);
        pixel |= alpha << var.transp.offset;
    }
    return pixel;
}

void write_pixel(uint8_t* base,
                 long stride,
                 const fb_var_screeninfo& var,
                 int x,
                 int y,
                 uint32_t pixel) {
    uint8_t* dst = base + static_cast<long>(y) * stride + static_cast<long>(x) * (var.bits_per_pixel / 8);
    switch (var.bits_per_pixel) {
        case 16:
            *reinterpret_cast<uint16_t*>(dst) = static_cast<uint16_t>(pixel);
            break;
        case 24:
            dst[0] = static_cast<uint8_t>(pixel & 0xff);
            dst[1] = static_cast<uint8_t>((pixel >> 8) & 0xff);
            dst[2] = static_cast<uint8_t>((pixel >> 16) & 0xff);
            break;
        case 32:
            *reinterpret_cast<uint32_t*>(dst) = pixel;
            break;
        default:
            break;
    }
}

uint32_t read_pixel(const uint8_t* base,
                    long stride,
                    const fb_var_screeninfo& var,
                    int x,
                    int y) {
    const uint8_t* src = base + static_cast<long>(y) * stride +
                         static_cast<long>(x) * (var.bits_per_pixel / 8);
    switch (var.bits_per_pixel) {
        case 16:
            return *reinterpret_cast<const uint16_t*>(src);
        case 24:
            return static_cast<uint32_t>(src[0]) |
                   (static_cast<uint32_t>(src[1]) << 8) |
                   (static_cast<uint32_t>(src[2]) << 16);
        case 32:
            return *reinterpret_cast<const uint32_t*>(src);
        default:
            return 0;
    }
}

uint32_t framebuffer_checksum(const uint8_t* base, size_t length) {
    uint32_t checksum = 2166136261U;
    for (size_t i = 0; i < length; ++i) {
        checksum = (checksum ^ base[i]) * 16777619U;
    }
    return checksum;
}

bool heart_mask(double nx, double ny) {
    const double x = nx * 1.15;
    const double y = ny * 1.15;
    const double a = x * x + y * y - 1.0;
    return (a * a * a - x * x * y * y * y) <= 0.0;
}

}  // namespace

int main() {
    int fd = open("/dev/graphics/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fail("open /dev/graphics/fb0 failed");
        return 1;
    }

    fb_fix_screeninfo fix {};
    if (ioctl(fd, FBIOGET_FSCREENINFO, &fix) == -1) {
        fail("FBIOGET_FSCREENINFO failed");
        close(fd);
        return 1;
    }

    fb_var_screeninfo var {};
    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) == -1) {
        fail("FBIOGET_VSCREENINFO failed");
        close(fd);
        return 1;
    }

    if (var.bits_per_pixel != 16 && var.bits_per_pixel != 24 && var.bits_per_pixel != 32) {
        fprintf(stderr, "color: unsupported bpp %u\n", var.bits_per_pixel);
        close(fd);
        return 1;
    }

    fprintf(stderr,
            "color: %ux%u virtual=%ux%u offset=%u,%u bpp=%u stride=%u smem=%u "
            "rgba=%u/%u,%u/%u,%u/%u,%u/%u\n",
            var.xres,
            var.yres,
            var.xres_virtual,
            var.yres_virtual,
            var.xoffset,
            var.yoffset,
            var.bits_per_pixel,
            fix.line_length,
            fix.smem_len,
            var.red.offset,
            var.red.length,
            var.green.offset,
            var.green.length,
            var.blue.offset,
            var.blue.length,
            var.transp.offset,
            var.transp.length);

    size_t map_size = fix.smem_len;
    if (map_size == 0) {
        map_size = static_cast<size_t>(fix.line_length) * var.yres_virtual;
    }
    void* map = mmap(nullptr, map_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        fail("mmap framebuffer failed");
        close(fd);
        return 1;
    }

    uint8_t* pixels = static_cast<uint8_t*>(map);
    const uint32_t background = pack_pixel(var, kBackgroundR, kBackgroundG, kBackgroundB);
    const uint32_t heart = pack_pixel(var, kHeartR, kHeartG, kHeartB);

    const unsigned int draw_width = var.xres;
    const unsigned int draw_height = var.yres;
    const unsigned int page_count = var.yres == 0 ? 0 : var.yres_virtual / var.yres;
    const unsigned int draw_pages = page_count >= 2 ? 2 : 1;
    const size_t page_size = static_cast<size_t>(fix.line_length) * draw_height;
    const size_t x_offset = static_cast<size_t>(var.xoffset) * (var.bits_per_pixel / 8);

    const double cx = (static_cast<double>(draw_width) - 1.0) * 0.5;
    const double cy = static_cast<double>(draw_height) * 0.45;
    const double size_ref = static_cast<double>((draw_width < draw_height) ? draw_width : draw_height);
    const double scale = size_ref * 0.24;

    for (unsigned int page = 0; page < draw_pages; ++page) {
        const unsigned int page_yoffset = page * draw_height;
        const size_t page_offset = static_cast<size_t>(page_yoffset) * fix.line_length + x_offset;
        if (page_offset > map_size || page_size > map_size - page_offset) {
            fprintf(stderr,
                    "color: framebuffer page exceeds mapping: page=%u offset=%zu size=%zu map=%zu\n",
                    page,
                    page_offset,
                    page_size,
                    map_size);
            munmap(map, map_size);
            close(fd);
            return 1;
        }
        uint8_t* visible = pixels + page_offset;

        for (unsigned int y = 0; y < draw_height; ++y) {
            for (unsigned int x = 0; x < draw_width; ++x) {
                const double nx = (static_cast<double>(x) - cx) / scale;
                const double ny = (cy - static_cast<double>(y)) / scale;
                write_pixel(visible,
                            fix.line_length,
                            var,
                            static_cast<int>(x),
                            static_cast<int>(y),
                            heart_mask(nx, ny) ? heart : background);
            }
        }

        fprintf(stderr,
                "color: page %u yoffset=%u checksum=%08x corner=%08x center=%08x\n",
                page,
                page_yoffset,
                framebuffer_checksum(visible, page_size),
                read_pixel(visible, fix.line_length, var, 0, 0),
                read_pixel(visible,
                           fix.line_length,
                           var,
                           static_cast<int>(draw_width / 2),
                           static_cast<int>(draw_height / 2)));
    }

    unsigned int target_yoffset = var.yoffset;
    if (target_yoffset + draw_height > var.yres_virtual) {
        target_yoffset = 0;
    }

    if (ioctl(fd, FBIOBLANK, FB_BLANK_POWERDOWN) == -1) {
        fail("FBIOBLANK powerdown failed");
    }
    usleep(100000);
    if (ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK) == -1) {
        fail("FBIOBLANK unblank failed");
    }

    var.yoffset = target_yoffset;
    var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
    if (ioctl(fd, FBIOPAN_DISPLAY, &var) == -1) {
        fail("FBIOPAN_DISPLAY failed");
        munmap(map, map_size);
        close(fd);
        return 1;
    }

    if (!wake_backlight()) {
        fprintf(stderr, "color: no writable backlight node found\n");
    }
    fprintf(stderr, "color: displayed framebuffer page at yoffset=%u\n", target_yoffset);

    munmap(map, map_size);
    close(fd);
    return 0;
}
