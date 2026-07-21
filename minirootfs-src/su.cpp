#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

constexpr const char* kSuSocketPath = "/run/minirootfs-su.sock";
constexpr uint32_t kSuProtocolVersion = 1;
constexpr uint32_t kSuFlagCommand = 1u << 0;
constexpr uint32_t kSuFlagInteractive = 1u << 1;
constexpr uint32_t kSuMaxCommandLength = 4096;
constexpr const char* kSuVersionString = "minirootfs su 1.0";

struct SuRequestHeader {
    uint32_t version;
    uint32_t uid;
    uint32_t flags;
    uint32_t command_length;
};

struct SuResponseHeader {
    uint32_t version;
    int32_t status;
    uint32_t flags;
    uint32_t reserved;
};

bool read_full(int fd, void* buffer, size_t size) {
    size_t offset = 0;
    while (offset < size) {
        ssize_t n = read(fd, static_cast<char*>(buffer) + offset, size - offset);
        if (n == 0) {
            return false;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool write_full(int fd, const void* buffer, size_t size) {
    size_t offset = 0;
    while (offset < size) {
        ssize_t n = write(fd, static_cast<const char*>(buffer) + offset, size - offset);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool connect_socket(int* out_fd) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "su: socket failed: %s\n", strerror(errno));
        return false;
    }

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, kSuSocketPath, sizeof(addr.sun_path) - 1);

    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == -1) {
        fprintf(stderr, "su: connect %s failed: %s\n", kSuSocketPath, strerror(errno));
        close(fd);
        return false;
    }

    *out_fd = fd;
    return true;
}

bool parse_uid(const char* text, uint32_t* out_uid) {
    char* end = nullptr;
    unsigned long value = strtoul(text, &end, 10);
    if (text[0] == 0 || end == text || *end != 0 || value > 0xffffffffUL) {
        return false;
    }
    *out_uid = static_cast<uint32_t>(value);
    return true;
}

void print_usage() {
    fprintf(stderr, "usage: su [-v] [uid] [-c command]\n");
}

bool bridge_command_output(int fd, int32_t* out_status) {
    char buffer[1024];
    size_t pending = 0;
    while (pending < sizeof(SuResponseHeader)) {
        ssize_t n = read(fd, buffer + pending, sizeof(buffer) - pending);
        if (n == 0) {
            return false;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        pending += static_cast<size_t>(n);
        if (pending >= sizeof(SuResponseHeader)) {
            break;
        }
    }

    SuResponseHeader response {};
    memcpy(&response, buffer, sizeof(response));
    if (response.version != kSuProtocolVersion || response.status != 0) {
        *out_status = response.status;
        return true;
    }

    size_t offset = sizeof(response);
    if (pending > offset) {
        if (!write_full(STDOUT_FILENO, buffer + offset, pending - offset)) {
            return false;
        }
    }

    for (;;) {
        ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n == 0) {
            *out_status = 0;
            return true;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (!write_full(STDOUT_FILENO, buffer, static_cast<size_t>(n))) {
            return false;
        }
    }
}

bool run_interactive(int fd) {
    SuResponseHeader response {};
    if (!read_full(fd, &response, sizeof(response))) {
        fprintf(stderr, "su: failed to receive startup response\n");
        return false;
    }
    if (response.version != kSuProtocolVersion || response.status != 0) {
        fprintf(stderr, "su: request rejected (%d)\n", response.status);
        return false;
    }

    char buffer[1024];
    for (;;) {
        ssize_t in_n = read(STDIN_FILENO, buffer, sizeof(buffer));
        if (in_n == 0) {
            shutdown(fd, SHUT_WR);
            break;
        }
        if (in_n < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "su: stdin read failed: %s\n", strerror(errno));
            return false;
        }
        if (!write_full(fd, buffer, static_cast<size_t>(in_n))) {
            fprintf(stderr, "su: socket write failed: %s\n", strerror(errno));
            return false;
        }

        ssize_t out_n = read(fd, buffer, sizeof(buffer));
        if (out_n == 0) {
            return true;
        }
        if (out_n < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "su: socket read failed: %s\n", strerror(errno));
            return false;
        }
        if (!write_full(STDOUT_FILENO, buffer, static_cast<size_t>(out_n))) {
            fprintf(stderr, "su: stdout write failed\n");
            return false;
        }
    }

    while (true) {
        ssize_t out_n = read(fd, buffer, sizeof(buffer));
        if (out_n == 0) {
            return true;
        }
        if (out_n < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "su: socket read failed: %s\n", strerror(errno));
            return false;
        }
        if (!write_full(STDOUT_FILENO, buffer, static_cast<size_t>(out_n))) {
            fprintf(stderr, "su: stdout write failed\n");
            return false;
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    bool interactive = true;
    uint32_t uid = 0;
    const char* command = nullptr;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-v") == 0) {
            if (argc != 2) {
                print_usage();
                return 1;
            }
            puts(kSuVersionString);
            return 0;
        }
        if (strcmp(argv[i], "-c") == 0) {
            if (i + 1 >= argc || command != nullptr) {
                print_usage();
                return 1;
            }
            interactive = false;
            command = argv[++i];
            continue;
        }
        if (argv[i][0] == '-') {
            print_usage();
            return 1;
        }
        if (uid != 0 || !parse_uid(argv[i], &uid)) {
            print_usage();
            return 1;
        }
    }

    SuRequestHeader request {};
    request.version = kSuProtocolVersion;
    request.uid = uid;
    request.flags = interactive ? kSuFlagInteractive : kSuFlagCommand;
    request.command_length = command ? static_cast<uint32_t>(strlen(command)) : 0;
    if (request.command_length > kSuMaxCommandLength) {
        fprintf(stderr, "su: command too long\n");
        return 1;
    }

    int fd = -1;
    if (!connect_socket(&fd)) {
        return 1;
    }

    bool ok = write_full(fd, &request, sizeof(request));
    if (ok && request.command_length > 0) {
        ok = write_full(fd, command, request.command_length);
    }
    if (!ok) {
        fprintf(stderr, "su: failed to send request\n");
        close(fd);
        return 1;
    }

    if (interactive) {
        bool session_ok = run_interactive(fd);
        close(fd);
        return session_ok ? 0 : 1;
    }

    int32_t status = -1;
    bool command_ok = bridge_command_output(fd, &status);
    close(fd);
    if (!command_ok) {
        fprintf(stderr, "su: command session failed\n");
        return 1;
    }
    if (status < 0) {
        fprintf(stderr, "su: request rejected (%d)\n", status);
        return 1;
    }
    return status;
}
