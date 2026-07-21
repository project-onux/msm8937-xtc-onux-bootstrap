#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

namespace {

volatile sig_atomic_t g_stop = 0;

void handle_signal(int) {
    g_stop = 1;
}

void log_line(const char* fmt, ...) {
    char message[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);

    char line[640];
    int length = snprintf(line, sizeof(line), "<6>[wcnss-bootstrap] %s\n", message);
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        write(fd, line, static_cast<size_t>(length));
        close(fd);
    }
}

}  // namespace

int main() {
    signal(SIGTERM, handle_signal);
    signal(SIGINT, handle_signal);

    int fd = -1;
    for (int attempt = 1; attempt <= 300 && !g_stop; ++attempt) {
        fd = open("/dev/wcnss_wlan", O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            break;
        }
        if (attempt == 1 || attempt % 50 == 0) {
            log_line("waiting for /dev/wcnss_wlan attempt=%d: %s", attempt, strerror(errno));
        }
        usleep(100000);
    }

    if (fd < 0) {
        log_line("open /dev/wcnss_wlan failed: %s", strerror(errno));
        return 1;
    }

    log_line("opened /dev/wcnss_wlan O_RDWR; subsystem trigger active");
    unsigned char buffer[4096];
    while (!g_stop) {
        ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count > 0) {
            log_line("received %zd bytes from WCNSS", count);
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            usleep(100000);
            continue;
        }
        log_line("read /dev/wcnss_wlan returned %zd: %s", count,
                 count < 0 ? strerror(errno) : "EOF");
        sleep(1);
    }

    close(fd);
    log_line("stopped");
    return 0;
}
