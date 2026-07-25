// onux-fbcon: user-space framebuffer terminal for the XTC Z8A watch.
//
// Provides a VT100-style ASCII terminal on /dev/graphics/fb0 (320x360
// RGBA8888, double-buffered). Allocates a PTY, renders its output through
// an 8x16 font, and exposes a Unix socket for attach/wake/blank/pause/
// resume control. Default state is blank; the screen wakes on attach.
//
// The program multiplexes the PTY master fd and the control socket.

#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <poll.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/input-event-codes.h>

#include "font_8x16.h"

namespace {

constexpr const char* kFbPath = "/dev/graphics/fb0";
constexpr const char* kSockPath = "/run/onux/fbcon.sock";
constexpr const char* kPtsLink = "/dev/ttyOnux0";
constexpr const char* kShell = "/bin/sh";
constexpr const char* kBacklightPath = "/sys/class/leds/lcd-backlight/brightness";
constexpr const char* kTouchPath = "/dev/input/event28";

constexpr int kCols = 40;   // 320 / 8
constexpr int kRows = 22;   // 360 / 16
constexpr int kGlyphW = FONT_W;
constexpr int kGlyphH = FONT_H;
constexpr int kFps = 30;
constexpr int kFrameUs = 1000000 / kFps;

// Scrollback history above the visible 22 rows. Lets a swipe-up reveal
// output that scrolled off the top of the screen.
constexpr int kScrollbackMax = 200;

// 16 ANSI colors as {r,g,b}
const uint8_t kColors[16][3] = {
    {  0,  0,  0}, {170,  0,  0}, {  0,170,  0}, {170, 85,  0},
    {  0,  0,170}, {170,  0,170}, {  0,170,170}, {170,170,170},
    { 85, 85, 85}, {255, 85, 85}, { 85,255, 85}, {255,255, 85},
    { 85, 85,255}, {255, 85,255}, { 85,255,255}, {255,255,255},
};

void log_msg(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[fbcon] %s\n", buf);
    int kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kmsg >= 0) {
        dprintf(kmsg, "[fbcon] %.*s\n", n, buf);
        close(kmsg);
    }
}

bool write_file(const char* path, const char* value) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = write(fd, value, strlen(value));
    close(fd);
    return n == static_cast<ssize_t>(strlen(value));
}

// ---- Framebuffer ----

struct Fb {
    int fd = -1;
    struct fb_fix_screeninfo fix {};
    struct fb_var_screeninfo var {};
    uint8_t* mem = nullptr;
    size_t map_size = 0;
    bool paused = false;
};

bool fb_open(Fb& fb) {
    fb.fd = open(kFbPath, O_RDWR | O_CLOEXEC);
    if (fb.fd < 0) {
        log_msg("open %s failed: %s", kFbPath, strerror(errno));
        return false;
    }
    if (ioctl(fb.fd, FBIOGET_FSCREENINFO, &fb.fix) < 0 ||
        ioctl(fb.fd, FBIOGET_VSCREENINFO, &fb.var) < 0) {
        log_msg("fb info failed: %s", strerror(errno));
        close(fb.fd);
        fb.fd = -1;
        return false;
    }
    fb.map_size = fb.fix.smem_len;
    if (fb.map_size == 0) {
        fb.map_size = static_cast<size_t>(fb.fix.line_length) * fb.var.yres_virtual;
    }
    fb.mem = static_cast<uint8_t*>(
        mmap(nullptr, fb.map_size, PROT_READ | PROT_WRITE, MAP_SHARED, fb.fd, 0));
    if (fb.mem == MAP_FAILED) {
        log_msg("mmap failed: %s", strerror(errno));
        fb.mem = nullptr;
        close(fb.fd);
        fb.fd = -1;
        return false;
    }
    // Expose /dev/fb0 as a convenience symlink. ueventd creates
    // /dev/graphics/fb0 late, so the symlink init.cpp tried to make
    // earlier in boot usually fails. Recreate it here now that we
    // know the real node exists.
    unlink("/dev/fb0");
    if (symlink(kFbPath, "/dev/fb0") < 0 && errno != EEXIST) {
        log_msg("symlink /dev/fb0 -> %s failed: %s", kFbPath, strerror(errno));
    } else {
        log_msg("symlink /dev/fb0 -> %s", kFbPath);
    }
    log_msg("fb0 %ux%u bpp=%u stride=%u smem=%u pages=%u",
            fb.var.xres, fb.var.yres, fb.var.bits_per_pixel,
            fb.fix.line_length, fb.fix.smem_len,
            fb.var.yres_virtual / fb.var.yres);
    return true;
}

int fb_page_count(const Fb& fb) {
    if (fb.var.yres == 0) return 1;
    return static_cast<int>(fb.var.yres_virtual / fb.var.yres);
}

uint8_t* fb_page_base(Fb& fb, int page) {
    size_t offset = static_cast<size_t>(page) * fb.var.yres * fb.fix.line_length;
    return fb.mem + offset;
}

void fb_pan(Fb& fb, int page) {
    fb.var.yoffset = static_cast<unsigned>(page) * fb.var.yres;
    fb.var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
    if (ioctl(fb.fd, FBIOPAN_DISPLAY, &fb.var) < 0) {
        log_msg("pan page %d failed: %s", page, strerror(errno));
    }
}

void fb_blank(Fb& fb, bool blank) {
    if (blank) {
        ioctl(fb.fd, FBIOBLANK, FB_BLANK_POWERDOWN);
        write_file(kBacklightPath, "0");
    } else {
        ioctl(fb.fd, FBIOBLANK, FB_BLANK_UNBLANK);
        write_file(kBacklightPath, "200");
    }
}

uint32_t fb_pack_pixel(uint8_t r, uint8_t g, uint8_t b) {
    return (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

// ---- Terminal ----

struct Cell {
    uint8_t ch = ' ';
    uint8_t fg = 7;
    uint8_t bg = 0;
};

struct Terminal {
    Cell grid[kRows * kCols];
    Cell scrollback[kScrollbackMax * kCols];
    int scrollback_count = 0;   // rows currently held (0..kScrollbackMax)
    int scroll_offset = 0;      // 0 = live bottom; >0 = N rows back in history
    int cur_row = 0;
    int cur_col = 0;
    bool dirty = true;
    uint8_t cur_fg = 7;
    uint8_t cur_bg = 0;
    bool bold = false;
    bool blanked = true;  // screen physically off until wake
};

// Push the topmost grid row into the scrollback ring before it gets
// overwritten by a scroll-up. Drops the oldest history row when full.
void scrollback_push(Terminal& t, const Cell* row) {
    if (t.scrollback_count >= kScrollbackMax) {
        memmove(t.scrollback, t.scrollback + kCols,
                sizeof(Cell) * kCols * (kScrollbackMax - 1));
        t.scrollback_count = kScrollbackMax - 1;
    }
    memcpy(t.scrollback + t.scrollback_count * kCols, row, sizeof(Cell) * kCols);
    t.scrollback_count++;
}

// Return a pointer to logical row `vis` (0 = top of visible window).
// The logical buffer is [scrollback(0..count-1), grid(0..kRows-1)];
// the visible window starts at index (scrollback_count - scroll_offset).
const Cell* term_get_row(const Terminal& t, int vis) {
    int start = t.scrollback_count - t.scroll_offset;
    int idx = start + vis;
    if (idx < 0) idx = 0;
    int total = t.scrollback_count + kRows;
    if (idx >= total) idx = total - 1;
    if (idx < t.scrollback_count) {
        return &t.scrollback[idx * kCols];
    }
    return &t.grid[(idx - t.scrollback_count) * kCols];
}

void term_clear(Terminal& t) {
    for (int i = 0; i < kRows * kCols; ++i) {
        t.grid[i] = Cell{};
    }
    t.scrollback_count = 0;
    t.scroll_offset = 0;
    t.dirty = true;
}

void term_clear_line(Terminal& t, int row) {
    for (int c = 0; c < kCols; ++c) {
        t.grid[row * kCols + c] = Cell{};
    }
    t.dirty = true;
}

void term_scroll_up(Terminal& t) {
    scrollback_push(t, t.grid);
    memmove(t.grid, t.grid + kCols, sizeof(Cell) * kCols * (kRows - 1));
    for (int c = 0; c < kCols; ++c) {
        t.grid[(kRows - 1) * kCols + c] = Cell{};
    }
    t.dirty = true;
}

void term_put_char(Terminal& t, char ch) {
    if (t.cur_row >= kRows) {
        term_scroll_up(t);
        t.cur_row = kRows - 1;
    }
    Cell& cell = t.grid[t.cur_row * kCols + t.cur_col];
    cell.ch = static_cast<uint8_t>(ch);
    cell.fg = t.bold ? (t.cur_fg < 8 ? t.cur_fg + 8 : t.cur_fg) : t.cur_fg;
    cell.bg = t.cur_bg;
    t.dirty = true;
    ++t.cur_col;
    if (t.cur_col >= kCols) {
        t.cur_col = 0;
        ++t.cur_row;
    }
}

void term_newline(Terminal& t) {
    t.cur_col = 0;
    ++t.cur_row;
    if (t.cur_row >= kRows) {
        term_scroll_up(t);
        t.cur_row = kRows - 1;
    }
}

// ---- ANSI parser ----

enum class ParseState { Ground, Esc, Csi };

struct Parser {
    ParseState state = ParseState::Ground;
    int params[8];
    int nparams = 0;
    int cur_param = 0;
    bool has_param = false;
};

void csi_dispatch(Terminal& t, Parser& p, char cmd) {
    for (int i = p.nparams; i < 8; ++i) p.params[i] = 0;
    switch (cmd) {
        case 'H': {  // cursor position
            int row = p.params[0] > 0 ? p.params[0] - 1 : 0;
            int col = p.params[1] > 0 ? p.params[1] - 1 : 0;
            t.cur_row = row < kRows ? row : kRows - 1;
            t.cur_col = col < kCols ? col : kCols - 1;
            break;
        }
        case 'A': {  // cursor up
            int n = p.params[0] > 0 ? p.params[0] : 1;
            t.cur_row = (t.cur_row - n < 0) ? 0 : t.cur_row - n;
            break;
        }
        case 'B': {  // cursor down
            int n = p.params[0] > 0 ? p.params[0] : 1;
            t.cur_row = (t.cur_row + n >= kRows) ? kRows - 1 : t.cur_row + n;
            break;
        }
        case 'C': {  // cursor forward
            int n = p.params[0] > 0 ? p.params[0] : 1;
            t.cur_col = (t.cur_col + n >= kCols) ? kCols - 1 : t.cur_col + n;
            break;
        }
        case 'D': {  // cursor back
            int n = p.params[0] > 0 ? p.params[0] : 1;
            t.cur_col = (t.cur_col - n < 0) ? 0 : t.cur_col - n;
            break;
        }
        case 'J': {  // erase display
            int mode = p.params[0];
            if (mode == 2) term_clear(t);
            else if (mode == 0) {
                // cursor to end
                for (int c = t.cur_col; c < kCols; ++c)
                    t.grid[t.cur_row * kCols + c] = Cell{};
                for (int r = t.cur_row + 1; r < kRows; ++r)
                    term_clear_line(t, r);
            } else if (mode == 1) {
                for (int r = 0; r < t.cur_row; ++r)
                    term_clear_line(t, r);
                for (int c = 0; c <= t.cur_col && c < kCols; ++c)
                    t.grid[t.cur_row * kCols + c] = Cell{};
            }
            break;
        }
        case 'K': {  // erase line
            int mode = p.params[0];
            if (mode == 0) {
                for (int c = t.cur_col; c < kCols; ++c)
                    t.grid[t.cur_row * kCols + c] = Cell{};
            } else if (mode == 1) {
                for (int c = 0; c <= t.cur_col && c < kCols; ++c)
                    t.grid[t.cur_row * kCols + c] = Cell{};
            } else if (mode == 2) {
                term_clear_line(t, t.cur_row);
            }
            break;
        }
        case 'm': {  // SGR
            if (p.nparams == 0) p.params[0] = 0;
            for (int i = 0; i < p.nparams; ++i) {
                int v = p.params[i];
                if (v == 0) { t.cur_fg = 7; t.cur_bg = 0; t.bold = false; }
                else if (v == 1) t.bold = true;
                else if (v == 22) t.bold = false;
                else if (v == 39) t.cur_fg = 7;
                else if (v == 49) t.cur_bg = 0;
                else if (v >= 30 && v <= 37) t.cur_fg = v - 30;
                else if (v >= 40 && v <= 47) t.cur_bg = v - 40;
                else if (v >= 90 && v <= 97) t.cur_fg = v - 90 + 8;
                else if (v >= 100 && v <= 107) t.cur_bg = v - 100 + 8;
            }
            break;
        }
    }
}

void parser_feed(Terminal& t, Parser& p, const char* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        unsigned char ch = static_cast<unsigned char>(data[i]);
        switch (p.state) {
            case ParseState::Ground:
                if (ch == 0x1b) {
                    p.state = ParseState::Esc;
                } else if (ch == '\r') {
                    t.cur_col = 0;
                } else if (ch == '\n') {
                    term_newline(t);
                } else if (ch == '\b') {
                    if (t.cur_col > 0) --t.cur_col;
                } else if (ch == '\t') {
                    int next = (t.cur_col / 8 + 1) * 8;
                    t.cur_col = (next >= kCols) ? kCols - 1 : next;
                } else if (ch >= 0x20 && ch <= 0x7e) {
                    term_put_char(t, static_cast<char>(ch));
                } else {
                    // non-ASCII: render as box
                    term_put_char(t, '#');
                }
                break;
            case ParseState::Esc:
                if (ch == '[') {
                    p.state = ParseState::Csi;
                    p.nparams = 0;
                    p.cur_param = 0;
                    p.has_param = false;
                } else if (ch == 'c') {
                    // RIS - full reset
                    term_clear(t);
                    t.cur_row = 0;
                    t.cur_col = 0;
                    t.cur_fg = 7;
                    t.cur_bg = 0;
                    t.bold = false;
                    p.state = ParseState::Ground;
                } else {
                    p.state = ParseState::Ground;
                }
                break;
            case ParseState::Csi:
                if (ch >= '0' && ch <= '9') {
                    p.cur_param = p.cur_param * 10 + (ch - '0');
                    p.has_param = true;
                } else if (ch == ';') {
                    if (p.nparams < 8) {
                        p.params[p.nparams++] = p.has_param ? p.cur_param : 0;
                    }
                    p.cur_param = 0;
                    p.has_param = false;
                } else if (ch >= 0x40 && ch <= 0x7e) {
                    if (p.nparams < 8) {
                        p.params[p.nparams++] = p.has_param ? p.cur_param : 0;
                    }
                    csi_dispatch(t, p, static_cast<char>(ch));
                    p.state = ParseState::Ground;
                } else {
                    p.state = ParseState::Ground;
                }
                break;
        }
    }
}

// ---- Rendering ----

void render_glyph(Fb& fb, int x, int y, uint8_t ch, uint8_t fg, uint8_t bg, int page) {
    uint8_t* base = fb_page_base(fb, page) + y * fb.fix.line_length + x * 4;
    int glyph_idx = -1;
    if (ch >= FONT_FIRST && ch <= FONT_LAST) {
        glyph_idx = ch - FONT_FIRST;
    }
    uint32_t fg_px = fb_pack_pixel(kColors[fg][0], kColors[fg][1], kColors[fg][2]);
    uint32_t bg_px = fb_pack_pixel(kColors[bg][0], kColors[bg][1], kColors[bg][2]);
    for (int r = 0; r < kGlyphH; ++r) {
        uint8_t row_bits = 0;
        if (glyph_idx >= 0) {
            row_bits = kFont8x16[glyph_idx][r];
        } else {
            // Non-ASCII: draw a full box (all bits set) except 1px border
            row_bits = (r == 0 || r == kGlyphH - 1) ? 0xFF : 0x7E;
        }
        uint32_t* dst = reinterpret_cast<uint32_t*>(base + r * fb.fix.line_length);
        for (int c = 0; c < kGlyphW; ++c) {
            dst[c] = (row_bits & (0x80 >> c)) ? fg_px : bg_px;
        }
    }
}

void term_render(Fb& fb, Terminal& t, int page) {
    uint8_t* page_base = fb_page_base(fb, page);
    // Clear the whole page to black first
    size_t page_size = static_cast<size_t>(fb.fix.line_length) * fb.var.yres;
    memset(page_base, 0, page_size);
    for (int r = 0; r < kRows; ++r) {
        const Cell* row = term_get_row(t, r);
        for (int c = 0; c < kCols; ++c) {
            const Cell& cell = row[c];
            int x = c * kGlyphW;
            int y = r * kGlyphH;
            render_glyph(fb, x, y, cell.ch, cell.fg, cell.bg, page);
        }
    }
    // Draw cursor block only when viewing the live bottom row.
    if (t.scroll_offset == 0 && t.cur_row < kRows && t.cur_col < kCols) {
        render_glyph(fb, t.cur_col * kGlyphW, t.cur_row * kGlyphH,
                     ' ', t.cur_bg, t.cur_fg, page);
    }
    fb_pan(fb, page);
}

// ---- PTY ----

int g_pty_master = -1;
char g_pty_slave[256] = {};

bool pty_create() {
    g_pty_master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (g_pty_master < 0) {
        log_msg("posix_openpt failed: %s", strerror(errno));
        return false;
    }
    if (grantpt(g_pty_master) < 0 || unlockpt(g_pty_master) < 0) {
        log_msg("grantpt/unlockpt failed: %s", strerror(errno));
        close(g_pty_master);
        g_pty_master = -1;
        return false;
    }
    const char* slave = ptsname(g_pty_master);
    if (!slave) {
        log_msg("ptsname failed");
        close(g_pty_master);
        g_pty_master = -1;
        return false;
    }
    snprintf(g_pty_slave, sizeof(g_pty_slave), "%s", slave);
    unlink(kPtsLink);
    if (symlink(g_pty_slave, kPtsLink) < 0) {
        log_msg("symlink %s -> %s failed: %s", kPtsLink, g_pty_slave, strerror(errno));
    }
    log_msg("pty master=%d slave=%s link=%s", g_pty_master, g_pty_slave, kPtsLink);
    return true;
}

// ---- Socket server ----

int g_sock_fd = -1;
volatile sig_atomic_t g_stop = 0;

void signal_handler(int) { g_stop = 1; }

bool sock_create() {
    mkdir("/run", 0755);
    mkdir("/run/onux", 0755);
    unlink(kSockPath);
    g_sock_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (g_sock_fd < 0) {
        log_msg("socket failed: %s", strerror(errno));
        return false;
    }
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, kSockPath, sizeof(addr.sun_path) - 1);
    mode_t old = umask(0);
    if (bind(g_sock_fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0 ||
        listen(g_sock_fd, 4) < 0) {
        log_msg("bind/listen failed: %s", strerror(errno));
        umask(old);
        close(g_sock_fd);
        g_sock_fd = -1;
        return false;
    }
    umask(old);
    chmod(kSockPath, 0666);
    log_msg("socket %s listening", kSockPath);
    return true;
}

// Alpine's OpenRC/init remounts /run on boot, which wipes the socket
// file out from under our listening fd. The fd stays valid but new
// clients can no longer connect to the (now-gone) path. Detect that
// and re-create the socket so late boot can still reach us.
//
// We use access(F_OK) rather than stat() because the static glibc on
// the build host routes stat() through the statx syscall, which this
// 4.9 kernel rejects with EINVAL (not ENOSYS), so glibc never falls
// back to stat64 and stat() always appears to fail. access() goes
// through faccessat, which the kernel supports.
void sock_ensure_alive() {
    if (access(kSockPath, F_OK) == 0) return;
    log_msg("socket %s vanished, recreating", kSockPath);
    if (g_sock_fd >= 0) {
        close(g_sock_fd);
        g_sock_fd = -1;
    }
    sock_create();
}

void handle_command(Fb& fb, Terminal& t, int client) {
    char cmd[64] = {};
    ssize_t n = read(client, cmd, sizeof(cmd) - 1);
    if (n <= 0) {
        close(client);
        return;
    }
    cmd[n] = '\0';
    // trim
    for (ssize_t i = n - 1; i >= 0; --i) {
        if (cmd[i] == '\n' || cmd[i] == '\r' || cmd[i] == ' ') {
            cmd[i] = '\0';
        } else {
            break;
        }
    }
    if (strcmp(cmd, "attach") == 0) {
        dprintf(client, "%s\n", g_pty_slave);
        if (t.blanked) {
            t.blanked = false;
            fb_blank(fb, false);
            t.dirty = true;
        }
    } else if (strcmp(cmd, "wake") == 0) {
        if (t.blanked) {
            t.blanked = false;
            fb_blank(fb, false);
            t.dirty = true;
        }
        dprintf(client, "ok\n");
    } else if (strcmp(cmd, "blank") == 0) {
        if (!t.blanked) {
            fb_blank(fb, true);
            t.blanked = true;
        }
        dprintf(client, "ok\n");
    } else if (strcmp(cmd, "pause") == 0) {
        fb.paused = true;
        dprintf(client, "ok\n");
    } else if (strcmp(cmd, "resume") == 0) {
        fb.paused = false;
        t.dirty = true;
        dprintf(client, "ok\n");
    } else if (strcmp(cmd, "status") == 0) {
        dprintf(client, "slave=%s blanked=%d paused=%d\n",
                g_pty_slave, t.blanked ? 1 : 0, fb.paused ? 1 : 0);
    } else {
        dprintf(client, "error: unknown command\n");
    }
    close(client);
}

// ---- Touch input (vertical swipe to scroll scrollback) ----

struct Touch {
    int fd = -1;
    bool touching = false;
    int start_y = 0;          // raw Y at finger-down
    int cur_y = 0;            // latest raw Y
    int drag_base_offset = 0; // scroll_offset when drag started
    int y_min = 0, y_max = 0;
    int y_code = ABS_Y;       // ABS_MT_POSITION_Y if multitouch, else ABS_Y
};

bool touch_open(Touch& t) {
    t.fd = open(kTouchPath, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (t.fd < 0) {
        log_msg("touch open %s failed: %s (touch disabled)", kTouchPath, strerror(errno));
        return false;
    }
    // The bt541 driver runtime-suspends shortly after boot even with
    // the fd held open, which stops event delivery. Force it resumed.
    write_file("/sys/class/input/event28/device/power/control", "on");
    struct input_absinfo ai{};
    // Prefer per-touch Y if the device reports it.
    if (ioctl(t.fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0 && ai.maximum > ai.minimum) {
        t.y_code = ABS_MT_POSITION_Y;
        t.y_min = ai.minimum;
        t.y_max = ai.maximum;
    } else if (ioctl(t.fd, EVIOCGABS(ABS_Y), &ai) == 0 && ai.maximum > ai.minimum) {
        t.y_code = ABS_Y;
        t.y_min = ai.minimum;
        t.y_max = ai.maximum;
    } else {
        log_msg("touch: no usable Y axis, touch disabled");
        close(t.fd);
        t.fd = -1;
        return false;
    }
    log_msg("touch fd=%d y_code=0x%x range=[%d,%d]",
            t.fd, t.y_code, t.y_min, t.y_max);
    return true;
}

// Apply a touch event frame. We track BTN_TOUCH for down/up and the Y
// axis for position. A vertical drag maps to scrollback rows: a
// full-screen swipe (~y_range) scrolls one page (kRows rows).
void touch_apply(Touch& t, Terminal& term, const struct input_event& ev) {
    if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
        if (ev.value) {
            t.touching = true;
            t.start_y = t.cur_y;
            t.drag_base_offset = term.scroll_offset;
        } else {
            t.touching = false;
            term.dirty = true;  // settle the final frame
        }
    } else if (ev.type == EV_ABS && ev.code == t.y_code) {
        t.cur_y = ev.value;
        if (t.touching) {
            int range = t.y_max - t.y_min;
            if (range <= 0) range = 360;
            // delta>0 = finger moved down = reveal older content above
            int delta = t.cur_y - t.start_y;
            int rows = (delta * kRows) / range;
            int new_off = t.drag_base_offset + rows;
            if (new_off < 0) new_off = 0;
            if (new_off > term.scrollback_count) new_off = term.scrollback_count;
            if (new_off != term.scroll_offset) {
                term.scroll_offset = new_off;
                term.dirty = true;
            }
        }
    }
}

// ---- Main daemon ----

int run_daemon() {
    signal(SIGTERM, signal_handler);
    signal(SIGINT, signal_handler);
    signal(SIGHUP, signal_handler);

    Fb fb;
    if (!fb_open(fb)) {
        return 1;
    }
    Terminal term;
    term_clear(term);
    Parser parser;

    if (!pty_create()) {
        return 1;
    }
    if (!sock_create()) {
        return 1;
    }
    Touch touch;
    touch_open(touch);

    // Start blanked
    fb_blank(fb, true);
    term.blanked = true;
    int display_page = 0;
    int draw_page = fb_page_count(fb) >= 2 ? 1 : 0;

    log_msg("daemon ready, cols=%d rows=%d", kCols, kRows);

    while (!g_stop) {
        struct pollfd fds[3];
        fds[0].fd = g_pty_master;
        fds[0].events = POLLIN;
        fds[1].fd = g_sock_fd;
        fds[1].events = POLLIN;
        fds[2].fd = touch.fd;       // -1 if unavailable
        fds[2].events = POLLIN;
        nfds_t nfds = (touch.fd >= 0) ? 3 : 2;
        int timeout = (term.dirty && !term.blanked && !fb.paused) ? kFrameUs / 1000 : 500;
        int n = poll(fds, nfds, timeout);
        if (n < 0 && errno != EINTR) {
            log_msg("poll failed: %s", strerror(errno));
            break;
        }
        if (fds[0].revents & POLLIN) {
            char buf[4096];
            ssize_t r = read(g_pty_master, buf, sizeof(buf));
            if (r > 0) {
                // New output: snap to the live bottom so it's visible.
                if (term.scroll_offset > 0) term.scroll_offset = 0;
                if (touch.touching) {
                    touch.start_y = touch.cur_y;
                    touch.drag_base_offset = 0;
                }
                parser_feed(term, parser, buf, static_cast<size_t>(r));
            }
        }
        if (fds[1].revents & POLLIN) {
            int client = accept4(g_sock_fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (client >= 0) {
                handle_command(fb, term, client);
            }
        }
        if (nfds >= 3 && (fds[2].revents & POLLIN)) {
            struct input_event ev;
            while (read(touch.fd, &ev, sizeof(ev)) == sizeof(ev)) {
                touch_apply(touch, term, ev);
            }
        }
        // If /run got remounted out from under us, re-create the
        // listening socket so late boot can still reach us. Cheap
        // stat() every loop is fine.
        sock_ensure_alive();
        if (term.dirty && !term.blanked && !fb.paused) {
            term_render(fb, term, draw_page);
            display_page = draw_page;
            draw_page = (draw_page == 0) ? 1 : 0;
            if (fb_page_count(fb) < 2) draw_page = display_page;
            term.dirty = false;
        }
    }

    fb_blank(fb, true);
    unlink(kSockPath);
    unlink(kPtsLink);
    close(g_pty_master);
    close(g_sock_fd);
    if (touch.fd >= 0) close(touch.fd);
    munmap(fb.mem, fb.map_size);
    close(fb.fd);
    log_msg("daemon exited");
    return 0;
}

// ---- Attach subcommand ----

int run_attach() {
    int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sock < 0) {
        fprintf(stderr, "socket: %s\n", strerror(errno));
        return 1;
    }
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, kSockPath, sizeof(addr.sun_path) - 1);
    if (connect(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        fprintf(stderr, "connect %s: %s\n", kSockPath, strerror(errno));
        close(sock);
        return 1;
    }
    if (write(sock, "attach\n", 6) < 0) {
        close(sock);
        return 1;
    }
    char slave[256] = {};
    ssize_t r = read(sock, slave, sizeof(slave) - 1);
    close(sock);
    if (r <= 0) {
        fprintf(stderr, "no response from fbcon\n");
        return 1;
    }
    slave[r] = '\0';
    for (ssize_t i = 0; i < r; ++i) {
        if (slave[i] == '\n' || slave[i] == '\r') slave[i] = '\0';
    }
    int fd = open(slave, O_RDWR | O_NOCTTY);
    if (fd < 0) {
        fprintf(stderr, "open %s: %s\n", slave, strerror(errno));
        return 1;
    }
    setsid();
    ioctl(fd, TIOCSCTTY, 0);
    dup2(fd, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2) close(fd);
    execl(kShell, kShell, "-i", nullptr);
    fprintf(stderr, "exec %s: %s\n", kShell, strerror(errno));
    return 1;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc >= 2 && strcmp(argv[1], "attach") == 0) {
        return run_attach();
    }
    return run_daemon();
}
