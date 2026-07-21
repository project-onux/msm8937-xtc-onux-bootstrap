#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <limits.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

char g_usb_controller[128] = {};
constexpr const char* kSuSocketPath = "/run/minirootfs-su.sock";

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

constexpr uint32_t kSuProtocolVersion = 1;
constexpr uint32_t kSuFlagCommand = 1u << 0;
constexpr uint32_t kSuFlagInteractive = 1u << 1;
constexpr uint32_t kSuMaxCommandLength = 4096;

void log_line(const char* level, const char* fmt, ...) {
    char msg[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[1024];
    snprintf(line, sizeof(line), "<%s>[minirootfs] %s\n", level, msg);

    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        write(fd, line, strlen(line));
        close(fd);
    }

    dprintf(STDERR_FILENO, "[minirootfs] %s\n", msg);
}

void log_info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[768];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log_line("6", "%s", buf);
}

void log_warn(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[768];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log_line("4", "%s", buf);
}

void log_err(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[768];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log_line("3", "%s", buf);
}

void ensure_dir(const char* path, mode_t mode) {
    if (mkdir(path, mode) == -1 && errno != EEXIST) {
        log_warn("mkdir %s failed: %s", path, strerror(errno));
    }
}

void ensure_path_mode(const char* path, mode_t mode) {
    if (chmod(path, mode) == -1) {
        log_warn("chmod %s failed: %s", path, strerror(errno));
    }
}

void ensure_path_owner(const char* path, uid_t uid, gid_t gid) {
    if (chown(path, uid, gid) == -1) {
        log_warn("chown %s failed: %s", path, strerror(errno));
    }
}

bool path_exists(const char* path) {
    struct stat st {};
    return stat(path, &st) == 0;
}

void ensure_path_metadata_if_exists(const char* path, mode_t mode, uid_t uid, gid_t gid) {
    if (!path_exists(path)) {
        return;
    }
    ensure_path_mode(path, mode);
    ensure_path_owner(path, uid, gid);
}

void ensure_node(const char* path, mode_t mode, dev_t dev) {
    struct stat st {};
    if (stat(path, &st) == 0) {
        return;
    }
    if (mknod(path, mode, dev) == -1 && errno != EEXIST) {
        log_warn("mknod %s failed: %s", path, strerror(errno));
    }
}

bool write_file(const char* path, const char* value) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        log_warn("open %s failed: %s", path, strerror(errno));
        return false;
    }
    size_t len = strlen(value);
    ssize_t n = write(fd, value, len);
    if (n < 0 || static_cast<size_t>(n) != len) {
        log_warn("write %s failed: %s", path, strerror(errno));
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

bool write_text_file(const char* path, const char* value, mode_t mode = 0644) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) {
        log_warn("create %s failed: %s", path, strerror(errno));
        return false;
    }
    size_t len = strlen(value);
    ssize_t n = write(fd, value, len);
    if (n < 0 || static_cast<size_t>(n) != len) {
        log_warn("write %s failed: %s", path, strerror(errno));
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

bool symlink_force(const char* target, const char* linkpath) {
    unlink(linkpath);
    if (symlink(target, linkpath) == -1) {
        log_warn("symlink %s -> %s failed: %s", linkpath, target, strerror(errno));
        return false;
    }
    return true;
}

bool read_line(const char* path, char* buf, size_t size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    ssize_t n = read(fd, buf, size - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = 0;
    char* nl = strchr(buf, '\n');
    if (nl) {
        *nl = 0;
    }
    return true;
}

bool get_cmdline_value(const char* key, char* out, size_t out_size) {
    char cmdline[2048] = {};
    if (!read_line("/proc/cmdline", cmdline, sizeof(cmdline))) {
        return false;
    }
    size_t key_len = strlen(key);
    char* p = cmdline;
    while (*p != 0) {
        while (*p == ' ') ++p;
        if (*p == 0) break;
        char* end = strchr(p, ' ');
        if (end) *end = 0;
        if (strncmp(p, key, key_len) == 0 && p[key_len] == '=') {
            strncpy(out, p + key_len + 1, out_size - 1);
            out[out_size - 1] = 0;
            return true;
        }
        if (!end) break;
        p = end + 1;
    }
    return false;
}

bool wait_for_path(const char* path, int retries, useconds_t sleep_us) {
    for (int i = 0; i < retries; ++i) {
        if (access(path, F_OK) == 0) {
            return true;
        }
        usleep(sleep_us);
    }
    return false;
}

void wait_and_fix_path_metadata(const char* path, mode_t mode, uid_t uid, gid_t gid,
                                int retries, useconds_t sleep_us) {
    if (!wait_for_path(path, retries, sleep_us)) {
        log_warn("path %s not ready for metadata repair", path);
        return;
    }
    ensure_path_mode(path, mode);
    ensure_path_owner(path, uid, gid);
}

bool wait_for_dir_entry(const char* dir_path, const char* prefix, int retries, useconds_t sleep_us) {
    for (int i = 0; i < retries; ++i) {
        DIR* dir = opendir(dir_path);
        if (dir) {
            struct dirent* ent;
            while ((ent = readdir(dir)) != nullptr) {
                if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                    continue;
                }
                if (strncmp(ent->d_name, prefix, strlen(prefix)) == 0) {
                    closedir(dir);
                    return true;
                }
            }
            closedir(dir);
        }
        usleep(sleep_us);
    }
    return false;
}

pid_t spawn_exec(char* const argv[], const char* tag) {
    pid_t pid = fork();
    if (pid < 0) {
        log_err("fork %s failed: %s", tag, strerror(errno));
        return -1;
    }
    if (pid == 0) {
        execv(argv[0], argv);
        _exit(127);
    }
    log_info("spawned %s pid=%d", tag, pid);
    return pid;
}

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

void reap_children_nonblocking() {
    for (;;) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid <= 0) {
            return;
        }
        log_info("reaped pid=%d status=0x%x", pid, status);
    }
}

void log_pipe_lines(const char* tag, int fd) {
    char buf[256];
    char line[384];
    size_t used = 0;

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            log_warn("%s log read failed: %s", tag, strerror(errno));
            break;
        }

        for (ssize_t i = 0; i < n; ++i) {
            char ch = buf[i];
            if (ch == '\r') {
                continue;
            }
            if (ch == '\n') {
                line[used] = 0;
                if (used != 0) {
                    log_info("%s | %s", tag, line);
                }
                used = 0;
                continue;
            }
            if (used + 1 < sizeof(line)) {
                line[used++] = ch;
            }
        }
    }

    if (used != 0) {
        line[used] = 0;
        log_info("%s | %s", tag, line);
    }
}

void start_service_script_async(const char* path, const char* name) {
    int pipefd[2];
    if (pipe(pipefd) == -1) {
        log_warn("pipe for %s failed: %s", name, strerror(errno));
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        log_err("fork %s failed: %s", name, strerror(errno));
        close(pipefd[0]);
        close(pipefd[1]);
        return;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO) {
            close(pipefd[1]);
        }
        char* const argv[] = {
            const_cast<char*>("/system/bin/busybox"),
            const_cast<char*>("sh"),
            const_cast<char*>(path),
            nullptr
        };
        execv("/system/bin/busybox", argv);
        dprintf(STDERR_FILENO, "exec %s failed: %s\n", path, strerror(errno));
        _exit(127);
    }

    close(pipefd[1]);
    log_info("service.d started %s pid=%d", name, pid);

    pid_t logger = fork();
    if (logger < 0) {
        log_warn("fork logger for %s failed: %s", name, strerror(errno));
        close(pipefd[0]);
        return;
    }
    if (logger == 0) {
        log_pipe_lines(name, pipefd[0]);
        close(pipefd[0]);
        _exit(0);
    }

    close(pipefd[0]);
    log_info("service.d logger %s pid=%d", name, logger);
}

void start_service_scripts() {
    ensure_dir("/service.d", 0755);
    ensure_dir("/etc", 0755);
    ensure_dir("/etc/service.d", 0755);

    const char* runner_path = "/tmp/run-service-d.sh";
    const char* runner_script =
        "#!/system/bin/busybox sh\n"
        "set -f\n"
        "found=0\n"
        "for base in /service.d /etc/service.d; do\n"
        "  for f in $(/system/bin/busybox ls -1 \"$base\" 2>/dev/null | /system/bin/busybox sort); do\n"
        "    p=\"$base/$f\"\n"
        "    [ -f \"$p\" ] || continue\n"
        "    found=1\n"
        "    echo \"SERVICE_D_START:$p\"\n"
        "    /system/bin/busybox sh \"$p\"\n"
        "    rc=$?\n"
        "    echo \"SERVICE_D_DONE:$p:$rc\"\n"
        "  done\n"
        "done\n"
        "[ \"$found\" = 1 ] || echo \"SERVICE_D_EMPTY\"\n";

    if (!write_text_file(runner_path, runner_script, 0755)) {
        log_warn("failed to write %s", runner_path);
        return;
    }

    start_service_script_async(runner_path, "service.d");
}

bool switch_identity(uid_t uid) {
    if (setgid(static_cast<gid_t>(uid)) == -1) {
        return false;
    }
    if (setuid(uid) == -1) {
        return false;
    }
    return true;
}

void exec_su_session(uid_t uid, const char* command, bool interactive, int client_fd) {
    setsid();
    if (dup2(client_fd, STDIN_FILENO) == -1 ||
        dup2(client_fd, STDOUT_FILENO) == -1 ||
        dup2(client_fd, STDERR_FILENO) == -1) {
        _exit(126);
    }
    if (client_fd > STDERR_FILENO) {
        close(client_fd);
    }
    if (!switch_identity(uid)) {
        _exit(125);
    }
    if (interactive) {
        char* const argv[] = {
            const_cast<char*>("/system/bin/busybox"),
            const_cast<char*>("sh"),
            const_cast<char*>("-i"),
            nullptr
        };
        execv("/system/bin/busybox", argv);
    } else {
        char* const argv[] = {
            const_cast<char*>("/system/bin/busybox"),
            const_cast<char*>("sh"),
            const_cast<char*>("-c"),
            const_cast<char*>(command),
            nullptr
        };
        execv("/system/bin/busybox", argv);
    }
    _exit(127);
}

void handle_su_client(int client_fd) {
    SuRequestHeader request {};
    if (!read_full(client_fd, &request, sizeof(request))) {
        log_warn("su request header read failed");
        close(client_fd);
        return;
    }

    SuResponseHeader response {};
    response.version = kSuProtocolVersion;
    response.status = -1;

    if (request.version != kSuProtocolVersion) {
        log_warn("su request version mismatch: %u", request.version);
        write_full(client_fd, &response, sizeof(response));
        close(client_fd);
        return;
    }
    if ((request.flags & kSuFlagInteractive) == 0 && (request.flags & kSuFlagCommand) == 0) {
        log_warn("su request missing execution mode");
        write_full(client_fd, &response, sizeof(response));
        close(client_fd);
        return;
    }
    if ((request.flags & kSuFlagInteractive) != 0 && (request.flags & kSuFlagCommand) != 0) {
        log_warn("su request has conflicting flags");
        write_full(client_fd, &response, sizeof(response));
        close(client_fd);
        return;
    }
    if (request.command_length > kSuMaxCommandLength) {
        log_warn("su request command too long: %u", request.command_length);
        write_full(client_fd, &response, sizeof(response));
        close(client_fd);
        return;
    }

    char command[kSuMaxCommandLength + 1] = {};
    if (request.command_length > 0) {
        if (!read_full(client_fd, command, request.command_length)) {
            log_warn("su request command read failed");
            write_full(client_fd, &response, sizeof(response));
            close(client_fd);
            return;
        }
        command[request.command_length] = 0;
    }

    bool interactive = (request.flags & kSuFlagInteractive) != 0;
    uid_t target_uid = static_cast<uid_t>(request.uid);
    log_info("su request uid=%u mode=%s", request.uid, interactive ? "interactive" : "command");

    response.status = 0;
    if (!write_full(client_fd, &response, sizeof(response))) {
        log_warn("su response write failed");
        close(client_fd);
        return;
    }

    exec_su_session(target_uid, command, interactive, client_fd);
}

void start_su_server() {
    unlink(kSuSocketPath);

    int server = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server < 0) {
        log_err("socket su server failed: %s", strerror(errno));
        return;
    }

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, kSuSocketPath, sizeof(addr.sun_path) - 1);

    if (bind(server, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == -1) {
        log_err("bind su server failed: %s", strerror(errno));
        close(server);
        return;
    }
    chmod(kSuSocketPath, 0666);

    if (listen(server, 8) == -1) {
        log_err("listen su server failed: %s", strerror(errno));
        close(server);
        unlink(kSuSocketPath);
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        log_err("fork su server failed: %s", strerror(errno));
        close(server);
        unlink(kSuSocketPath);
        return;
    }
    if (pid == 0) {
        log_info("su server listening on %s", kSuSocketPath);
        for (;;) {
            int client = accept(server, nullptr, nullptr);
            if (client < 0) {
                if (errno == EINTR) {
                    continue;
                }
                log_warn("accept su client failed: %s", strerror(errno));
                sleep(1);
                continue;
            }

            pid_t child = fork();
            if (child < 0) {
                log_warn("fork su client failed: %s", strerror(errno));
                close(client);
                continue;
            }
            if (child == 0) {
                close(server);
                handle_su_client(client);
                close(client);
                _exit(0);
            }

            close(client);
            reap_children_nonblocking();
        }
    }

    close(server);
    log_info("su server pid=%d", pid);
}

void mount_one(const char* src, const char* target, const char* fstype,
               unsigned long flags, const char* data, bool optional = false) {
    if (mount(src, target, fstype, flags, data) == -1 && !optional) {
        log_warn("mount %s on %s failed: %s", src ? src : "none", target, strerror(errno));
    }
}

bool mount_partition(const char* block, const char* mountpoint, const char* fstype,
                     unsigned long flags, const char* options) {
    ensure_dir(mountpoint, 0755);
    if (mount(block, mountpoint, fstype, flags, options) == -1) {
        log_warn("mount %s (%s) on %s failed: %s", block, fstype, mountpoint,
                 strerror(errno));
        return false;
    }

    log_info("mounted %s (%s) on %s", block, fstype, mountpoint);
    return true;
}

bool mount_android_partition(const char* block, const char* mountpoint, bool read_only) {
    return mount_partition(block, mountpoint, "ext4", read_only ? MS_RDONLY : 0, "");
}

bool is_mountpoint_ready(const char* path) {
    FILE* fp = fopen("/proc/mounts", "re");
    if (!fp) {
        log_warn("open /proc/mounts failed: %s", strerror(errno));
        return false;
    }

    char line[512];
    bool mounted = false;
    while (fgets(line, sizeof(line), fp)) {
        char src[256] = {};
        char target[256] = {};
        char fstype[64] = {};
        if (sscanf(line, "%255s %255s %63s", src, target, fstype) != 3) {
            continue;
        }
        if (strcmp(target, path) == 0) {
            mounted = true;
            break;
        }
    }

    fclose(fp);
    return mounted;
}

bool bind_mount_dir(const char* source, const char* target, mode_t mode) {
    ensure_dir(source, mode);
    ensure_path_mode(source, mode);
    ensure_path_owner(source, 0, 0);

    ensure_dir(target, mode);
    ensure_path_mode(target, mode);
    ensure_path_owner(target, 0, 0);

    if (mount(source, target, nullptr, MS_BIND, nullptr) == -1) {
        log_warn("bind mount %s on %s failed: %s", source, target, strerror(errno));
        return false;
    }

    ensure_path_mode(target, mode);
    ensure_path_owner(target, 0, 0);
    log_info("bind mounted %s on %s", source, target);
    return true;
}

void mount_stock_support_partitions() {
    struct SupportPartition {
        const char* block;
        const char* mountpoint;
        const char* fstype;
        unsigned long flags;
        const char* options;
    };

    const SupportPartition partitions[] = {
        {"/dev/block/mmcblk0p1", "/firmware", "vfat", MS_RDONLY | MS_NOSUID | MS_NODEV,
         "shortname=lower,uid=0,gid=0,dmask=0022,fmask=0133"},
        {"/dev/block/mmcblk0p12", "/dsp", "ext4", MS_RDONLY | MS_NOSUID | MS_NODEV, ""},
        {"/dev/block/mmcblk0p38", "/persist", "ext4", MS_NOSUID | MS_NODEV | MS_NOATIME, ""},
    };

    for (const auto& item : partitions) {
        if (!wait_for_path(item.block, 100, 100000)) {
            log_warn("support block node %s not ready", item.block);
            continue;
        }
        mount_partition(item.block, item.mountpoint, item.fstype, item.flags, item.options);
    }
}

void expose_ramdisk_firmware() {
    const char* source = "/system/etc/firmware";
    const char* target = "/etc/firmware";
    if (access(source, F_OK) != 0) {
        log_warn("ramdisk firmware directory missing");
        return;
    }

    ensure_dir("/etc", 0755);
    ensure_dir(target, 0755);
    if (mount(source, target, nullptr, MS_BIND, nullptr) == -1) {
        log_warn("bind mount %s on %s failed: %s", source, target, strerror(errno));
        return;
    }

    ensure_dir("/system/etc/firmware/wlan", 0755);
    ensure_dir("/system/etc/firmware/wlan/prima", 0755);
    symlink_force("/persist/WCNSS_qcom_wlan_nv.bin",
                  "/system/etc/firmware/wlan/prima/WCNSS_qcom_wlan_nv.bin");
    symlink_force("/persist/WCNSS_wlan_dictionary.dat",
                  "/system/etc/firmware/wlan/prima/WCNSS_wlan_dictionary.dat");
    log_info("exposed ramdisk firmware at %s", target);
}

void mount_onux_dirs_if_available() {
    if (!is_mountpoint_ready("/data")) {
        log_warn("/data not mounted, skip /data/onux dirs");
        return;
    }

    ensure_dir("/data/onux", 0755);
    ensure_path_mode("/data/onux", 0755);
    ensure_path_owner("/data/onux", 0, 0);

    struct ImageMount {
        const char* image;
        const char* mountpoint;
        mode_t mode;
    };

    const ImageMount images[] = {
        {"/data/onux/bin", "/bin", 0755},
        {"/data/onux/sbin", "/sbin", 0755},
        {"/data/onux/etc", "/etc", 0755},
        {"/data/onux/opt", "/opt", 0755},
        {"/data/onux/lib", "/lib", 0755},
        {"/data/onux/usr", "/usr", 0755},
        {"/data/onux/var", "/var", 0755},
        {"/data/onux/root", "/root", 0700},
        {"/data/onux/home", "/home", 0755},
    };

    for (const auto& item : images) {
        bind_mount_dir(item.image, item.mountpoint, item.mode);
    }
}

void run_busybox_once(char* const argv[], const char* tag) {
    pid_t pid = fork();
    if (pid < 0) {
        log_err("fork %s failed: %s", tag, strerror(errno));
        return;
    }
    if (pid == 0) {
        execv("/system/bin/busybox", argv);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    log_info("%s exited status=0x%x", tag, status);
}

void setup_stdio() {
    const char* candidates[] = {"/dev/ttyMSM0", "/dev/console", "/dev/tty0", "/dev/null"};
    for (const char* path : candidates) {
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            dup2(fd, STDIN_FILENO);
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO) close(fd);
            log_info("stdio attached to %s", path);
            return;
        }
    }
    log_warn("stdio attach failed");
}

void configure_iface(const char* ifname, const char* ip, const char* netmask) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        log_warn("socket for %s failed: %s", ifname, strerror(errno));
        return;
    }

    struct ifreq ifr {};
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);

    if (ioctl(fd, SIOCGIFFLAGS, &ifr) == -1) {
        log_warn("SIOCGIFFLAGS %s failed: %s", ifname, strerror(errno));
        close(fd);
        return;
    }
    ifr.ifr_flags |= IFF_UP | IFF_RUNNING;
    if (ioctl(fd, SIOCSIFFLAGS, &ifr) == -1) {
        log_warn("SIOCSIFFLAGS %s failed: %s", ifname, strerror(errno));
    }

    struct sockaddr_in sin {};
    sin.sin_family = AF_INET;
    inet_pton(AF_INET, ip, &sin.sin_addr);
    memcpy(&ifr.ifr_addr, &sin, sizeof(sin));
    if (ioctl(fd, SIOCSIFADDR, &ifr) == -1) {
        log_warn("SIOCSIFADDR %s failed: %s", ifname, strerror(errno));
    }

    inet_pton(AF_INET, netmask, &sin.sin_addr);
    memcpy(&ifr.ifr_netmask, &sin, sizeof(sin));
    if (ioctl(fd, SIOCSIFNETMASK, &ifr) == -1) {
        log_warn("SIOCSIFNETMASK %s failed: %s", ifname, strerror(errno));
    }

    close(fd);
    log_info("configured %s %s/%s", ifname, ip, netmask);
}

bool get_first_entry(const char* path, char* out, size_t out_size) {
    DIR* dir = opendir(path);
    if (!dir) {
        return false;
    }
    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        strncpy(out, ent->d_name, out_size - 1);
        out[out_size - 1] = 0;
        closedir(dir);
        return true;
    }
    closedir(dir);
    return false;
}

void run_early_device_scan() {
}

void fix_core_fs_permissions() {
    struct PathMeta {
        const char* path;
        mode_t mode;
        uid_t uid;
        gid_t gid;
    };

    static const PathMeta kCorePaths[] = {
        {"/dev", 0755, 0, 0},
        {"/dev/block", 0755, 0, 0},
        {"/dev/pts", 0755, 0, 0},
        {"/dev/usb-ffs", 0770, 0, 2000},
        {"/dev/usb-ffs/adb", 0770, 0, 2000},
        {"/dev/console", 0600, 0, 0},
        {"/dev/kmsg", 0600, 0, 0},
        {"/dev/null", 0666, 0, 0},
        {"/dev/ptmx", 0666, 0, 0},
        {"/dev/random", 0666, 0, 0},
        {"/dev/tty", 0666, 0, 0},
        {"/dev/tty0", 0660, 0, 1000},
        {"/dev/ttyMSM0", 0600, 1002, 1002},
        {"/dev/urandom", 0666, 0, 0},
        {"/proc", 0555, 0, 0},
        {"/proc/sys", 0555, 0, 0},
        {"/proc/sys/kernel", 0555, 0, 0},
        {"/proc/sys/net", 0555, 0, 0},
        {"/proc/sys/net/ipv4", 0555, 0, 0},
        {"/proc/sys/vm", 0555, 0, 0},
        {"/sys", 0555, 0, 0},
        {"/sys/class", 0555, 0, 0},
        {"/sys/devices", 0555, 0, 0},
        {"/sys/fs", 0755, 0, 0},
        {"/sys/fs/selinux", 0755, 0, 0},
        {"/sys/kernel", 0555, 0, 0},
        {"/sys/module", 0555, 0, 0},
    };

    for (size_t i = 0; i < sizeof(kCorePaths) / sizeof(kCorePaths[0]); ++i) {
        wait_and_fix_path_metadata(kCorePaths[i].path, kCorePaths[i].mode,
                                   kCorePaths[i].uid, kCorePaths[i].gid,
                                   50, 100000);
    }

    log_info("core /dev /proc /sys permissions repaired");
}

void start_ueventd() {
    if (access("/system/bin/ueventd", X_OK) != 0) {
        log_warn("ueventd binary missing");
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        log_err("fork ueventd failed: %s", strerror(errno));
        return;
    }
    if (pid == 0) {
        char* const argv[] = {
            const_cast<char*>("/system/bin/ueventd"),
            nullptr
        };
        execv("/system/bin/ueventd", argv);
        _exit(127);
    }
    log_info("ueventd pid=%d", pid);
}

void start_console_shell_if_available() {
    int probe = open("/dev/ttyMSM0", O_RDWR | O_CLOEXEC);
    if (probe < 0) {
        log_info("console tty not ready, skip local shell");
        return;
    }
    close(probe);

    pid_t pid = fork();
    if (pid < 0) {
        log_err("fork console shell failed: %s", strerror(errno));
        return;
    }
    if (pid == 0) {
        setsid();
        int fd = open("/dev/ttyMSM0", O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            log_err("open /dev/ttyMSM0 failed: %s", strerror(errno));
            _exit(127);
        }
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO) close(fd);
        log_info("console shell starting on ttyMSM0");
        char* const argv[] = {
            const_cast<char*>("/system/bin/busybox"),
            const_cast<char*>("sh"),
            const_cast<char*>("-i"),
            nullptr
        };
        execv("/system/bin/busybox", argv);
        log_err("exec console shell failed: %s", strerror(errno));
        _exit(127);
    }
    log_info("console shell pid=%d", pid);
}

void start_tcp_shell_server() {
    int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) {
        log_err("socket tcp shell failed: %s", strerror(errno));
        return;
    }

    int yes = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(2323);

    if (bind(server, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == -1) {
        log_err("bind tcp shell failed: %s", strerror(errno));
        close(server);
        return;
    }

    if (listen(server, 8) == -1) {
        log_err("listen tcp shell failed: %s", strerror(errno));
        close(server);
        return;
    }

    log_info("tcp shell listening on 2323");

    for (;;) {
        int client = accept(server, nullptr, nullptr);
        if (client < 0) {
            if (errno == EINTR) continue;
            log_warn("accept tcp shell failed: %s", strerror(errno));
            sleep(1);
            continue;
        }

        pid_t pid = fork();
        if (pid < 0) {
            log_warn("fork client shell failed: %s", strerror(errno));
            close(client);
            continue;
        }
        if (pid == 0) {
            dup2(client, STDIN_FILENO);
            dup2(client, STDOUT_FILENO);
            dup2(client, STDERR_FILENO);
            close(client);
            close(server);
            setsid();
            char* const argv[] = {
                const_cast<char*>("/system/bin/busybox"),
                const_cast<char*>("sh"),
                const_cast<char*>("-i"),
                nullptr
            };
            execv("/system/bin/busybox", argv);
            _exit(127);
        }

        close(client);
    }
}

void wait_for_iface_up(const char* preferred) {
    for (int i = 0; i < 30; ++i) {
        if (access(preferred, F_OK) == 0) {
            log_info("found iface %s", preferred);
            return;
        }
        usleep(200000);
    }
    log_warn("iface %s not found in time", preferred);
}

void setup_usb_gadget() {
    ensure_dir("/dev", 0755);
    ensure_dir("/dev/usb-ffs", 0770);
    ensure_dir("/dev/usb-ffs/adb", 0770);
    ensure_dir("/config", 0755);
    mount_one("configfs", "/config", "configfs", 0, "", true);
    ensure_dir("/config/usb_gadget", 0755);
    ensure_dir("/config/usb_gadget/g1", 0770);

    write_file("/config/usb_gadget/g1/bcdUSB", "0x0200");
    // msm8937's vendor configfs rules use the Qualcomm RNDIS function name.
    write_file("/config/usb_gadget/g1/idVendor", "0x05C6");
    write_file("/config/usb_gadget/g1/idProduct", "0x9024");

    char serial[128] = "1234567";
    get_cmdline_value("androidboot.serialno", serial, sizeof(serial));

    ensure_dir("/config/usb_gadget/g1/strings", 0755);
    ensure_dir("/config/usb_gadget/g1/strings/0x409", 0755);
    write_file("/config/usb_gadget/g1/strings/0x409/serialnumber", serial);
    write_file("/config/usb_gadget/g1/strings/0x409/manufacturer", "XTC");
    write_file("/config/usb_gadget/g1/strings/0x409/product", "Z8A rescue RNDIS");

    ensure_dir("/config/usb_gadget/g1/os_desc", 0755);
    write_file("/config/usb_gadget/g1/os_desc/use", "1");
    write_file("/config/usb_gadget/g1/os_desc/b_vendor_code", "0x1");
    write_file("/config/usb_gadget/g1/os_desc/qw_sign", "MSFT100");

    ensure_dir("/config/usb_gadget/g1/configs", 0755);
    ensure_dir("/config/usb_gadget/g1/configs/b.1", 0777);
    ensure_dir("/config/usb_gadget/g1/configs/b.1/strings", 0755);
    ensure_dir("/config/usb_gadget/g1/configs/b.1/strings/0x409", 0755);
    write_file("/config/usb_gadget/g1/configs/b.1/strings/0x409/configuration", "rndis_adb");
    write_file("/config/usb_gadget/g1/configs/b.1/MaxPower", "500");

    ensure_dir("/config/usb_gadget/g1/functions", 0755);
    ensure_dir("/config/usb_gadget/g1/functions/rndis.rndis", 0755);
    ensure_dir("/config/usb_gadget/g1/functions/ffs.adb", 0755);

    // The source name is the FunctionFS function name; the options carry uid/gid.
    mount_one("adb", "/dev/usb-ffs/adb", "functionfs", 0,
              "uid=2000,gid=2000", true);

    symlink_force("/config/usb_gadget/g1/configs/b.1", "/config/usb_gadget/g1/os_desc/b.1");

    log_info("usb gadget prepared: rndis.rndis + ffs.adb");
}

void start_dhcp_server(const char* ifname) {
    if (access("/system/bin/busybox", X_OK) != 0) {
        log_warn("busybox missing, DHCP server disabled");
        return;
    }

    char config[512];
    snprintf(config, sizeof(config),
             "interface %s\n"
             "start 192.168.7.10\n"
             "end 192.168.7.100\n"
             "option subnet 255.255.255.0\n"
             "option lease 864000\n"
             "option router 192.168.7.2\n",
             ifname);
    if (!write_text_file("/run/udhcpd.conf", config)) {
        return;
    }

    char* const argv[] = {
        const_cast<char*>("/system/bin/busybox"),
        const_cast<char*>("udhcpd"),
        const_cast<char*>("-f"),
        const_cast<char*>("/run/udhcpd.conf"),
        nullptr
    };
    spawn_exec(argv, "udhcpd");
}

void start_usb_stack() {
    pid_t pid = fork();
    if (pid < 0) {
        log_err("fork usb stack failed: %s", strerror(errno));
        return;
    }
    if (pid == 0) {
        log_info("usb stack child starting");
        setup_usb_gadget();

        if (g_usb_controller[0] == 0) {
            if (get_cmdline_value("androidboot.usbcontroller", g_usb_controller, sizeof(g_usb_controller))) {
                log_info("usb controller from cmdline: %s", g_usb_controller);
            } else if (get_cmdline_value("ro.boot.usbcontroller", g_usb_controller, sizeof(g_usb_controller))) {
                log_info("usb controller from cmdline: %s", g_usb_controller);
            } else {
                strncpy(g_usb_controller, "msm_hsusb", sizeof(g_usb_controller) - 1);
                log_info("usb controller defaulting to %s", g_usb_controller);
            }
        }

        pid_t adbd = fork();
        if (adbd == 0) {
            char* const adbd_argv[] = {
                const_cast<char*>("/system/bin/adbd"),
                const_cast<char*>("adbd"),
                const_cast<char*>("--root_seclabel=u:r:su:s0"),
                const_cast<char*>("--device_banner=minirootfs"),
                nullptr
            };
            execv("/system/bin/adbd", adbd_argv);
            _exit(127);
        }
        if (adbd > 0) {
            log_info("adbd pid=%d", adbd);
        } else {
            log_warn("fork adbd failed: %s", strerror(errno));
        }

        // FunctionFS endpoint numbering is kernel-dependent; wait for any ep* nodes.
        bool ffs_ready = wait_for_dir_entry("/dev/usb-ffs/adb", "ep", 200, 100000);
        if (!ffs_ready) {
            log_warn("FunctionFS adb endpoints not ready, continuing with RNDIS-only");
            if (adbd > 0) {
                int status = 0;
                pid_t result = waitpid(adbd, &status, WNOHANG);
                if (result == adbd) {
                    log_warn("adbd exited status=0x%x", status);
                }
            }
        } else {
            log_info("FunctionFS adb endpoints ready");
        }

        symlink_force("/config/usb_gadget/g1/functions/rndis.rndis",
                      "/config/usb_gadget/g1/configs/b.1/f1");
        if (ffs_ready) {
            symlink_force("/config/usb_gadget/g1/functions/ffs.adb",
                          "/config/usb_gadget/g1/configs/b.1/f2");
        }

        bool bound = false;
        if (!wait_for_path("/sys/class/udc/msm_hsusb", 100, 100000)) {
            log_warn("UDC /sys/class/udc/msm_hsusb not present");
        }
        for (int i = 0; i < 150; ++i) {
            int fd = open("/config/usb_gadget/g1/UDC", O_WRONLY | O_CLOEXEC);
            if (fd >= 0) {
                size_t len = strlen(g_usb_controller);
                if (write(fd, g_usb_controller, len) == (ssize_t)len) {
                    close(fd);
                    log_info("UDC=%s", g_usb_controller);
                    bound = true;
                    break;
                }
                int saved_errno = errno;
                close(fd);
                if (i == 0 || (i % 10) == 9) {
                    log_warn("write UDC=%s failed: %s", g_usb_controller,
                             strerror(saved_errno));
                }
            } else if (i == 0 || (i % 10) == 9) {
                log_warn("open UDC control failed: %s", strerror(errno));
            }
            usleep(200000);
        }
        if (!bound) {
            log_warn("no UDC found");
        }

        wait_for_iface_up("/sys/class/net/rndis0");
        wait_for_iface_up("/sys/class/net/usb0");
        configure_iface("rndis0", "192.168.7.2", "255.255.255.0");
        configure_iface("usb0", "192.168.7.2", "255.255.255.0");
        write_file("/proc/sys/net/ipv4/ip_forward", "1");
        start_dhcp_server("rndis0");

        log_info("starting tcp shell for USB clients");
        start_tcp_shell_server();
        _exit(0);
    }

    log_info("usb stack pid=%d", pid);
}

void install_busybox_applets() {
    static const char* kApplets[] = {
        "sh","ash","bash","login","mount","umount","ls","cp","mv","rm","ln",
        "mkdir","rmdir","cat","head","tail","more","less","wc","sort","uniq",
        "cut","tr","sed","awk","grep","egrep","fgrep","xargs","find","stat",
        "touch","chmod","chown","chroot","date","sleep","echo","printf","pwd",
        "env","id","whoami","hostname","ps","kill","killall","top","free","df",
        "du","dd","tar","gzip","gunzip","bzip2","xz","unzip","zcat","md5sum",
        "sha1sum","sha256sum","base64","base32","vi","editor","ip","ifconfig",
        "route","arp","ping","ping6","traceroute","netstat","ss","nslookup",
        "wget","curl","telnet","httpd","ftpd","tftp","udhcpc","udhcpd","blkid",
        "lsblk","fdisk","sfdisk","mkfs.ext2","mkfs.vfat","mke2fs","fsck",
        "mountpoint","dmesg","logread","reboot","poweroff","halt","getty",
        "mdev","syslogd","klogd","crond","crontab",
        nullptr
    };

    struct stat st {};
    if (stat("/system/bin/busybox", &st) != 0) {
        log_warn("busybox not found at /system/bin/busybox, skip applet symlinks");
        return;
    }

    int ok = 0;
    for (size_t i = 0; kApplets[i] != nullptr; ++i) {
        char linkpath[64];
        snprintf(linkpath, sizeof(linkpath), "/system/bin/%s", kApplets[i]);
        if (symlink_force("busybox", linkpath)) {
            ++ok;
        }
    }
    log_info("installed %d/%zu busybox applet symlinks in /system/bin", ok,
             [&]{ size_t n = 0; while (kApplets[n]) ++n; return n; }());
}

void clear_screen_before_handoff() {
    const char* backlight_paths[] = {
        "/sys/class/leds/lcd-backlight/brightness",
        "/sys/class/backlight/panel0-backlight/brightness",
        "/sys/class/backlight/backlight/brightness",
        nullptr
    };

    const char* fb_paths[] = {"/dev/graphics/fb0", "/dev/fb0", nullptr};
    for (size_t i = 0; fb_paths[i] != nullptr; ++i) {
        const char* path = fb_paths[i];
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }

        struct fb_fix_screeninfo finfo {};
        struct fb_var_screeninfo vinfo {};
        if (ioctl(fd, FBIOGET_FSCREENINFO, &finfo) == -1 ||
            ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) == -1) {
            log_warn("fb info %s failed: %s", path, strerror(errno));
            close(fd);
            continue;
        }

        size_t length = finfo.smem_len;
        if (length == 0) {
            length = static_cast<size_t>(finfo.line_length) * vinfo.yres_virtual;
        }
        if (length == 0) {
            log_warn("fb length %s is zero", path);
            close(fd);
            continue;
        }

        void* map = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (map == MAP_FAILED) {
            log_warn("mmap %s failed: %s", path, strerror(errno));
            close(fd);
            continue;
        }

        memset(map, 0, length);
        msync(map, length, MS_SYNC);
        munmap(map, length);
        ioctl(fd, FBIOBLANK, FB_BLANK_POWERDOWN);
        close(fd);
        for (size_t j = 0; backlight_paths[j] != nullptr; ++j) {
            write_file(backlight_paths[j], "0");
        }
        log_info("screen cleared and powered down via %s", path);
        return;
    }

    write_file("/sys/class/graphics/fb0/blank", "4");
    for (size_t j = 0; backlight_paths[j] != nullptr; ++j) {
        write_file(backlight_paths[j], "0");
    }
    log_info("screen powerdown fallback via fb0 blank");
}

void try_exec_real_init() {
    const char* candidates[] = {
        "/sbin/init",
        "/bin/init",
        "/system/bin/init",
        nullptr
    };

    for (size_t i = 0; candidates[i] != nullptr; ++i) {
        const char* path = candidates[i];
        if (access(path, X_OK) != 0) {
            continue;
        }
        clear_screen_before_handoff();
        log_info("handoff to real init: %s", path);
        char* const argv[] = {
            const_cast<char*>(path),
            nullptr
        };
        execv(path, argv);
        log_warn("exec %s failed: %s", path, strerror(errno));
    }

    log_info("no real init found, keeping minirootfs init alive");
}

}  // namespace

int main() {
    clearenv();
    setenv("PATH", "/system/bin:/bin:/sbin:/usr/bin:/usr/sbin", 1);
    setenv("LD_LIBRARY_PATH", "/lib:/usr/lib:/usr/local/lib:/system/lib:/system/lib/hw:/vendor/lib:/odm/lib", 1);
    setenv("LD_CONFIG_FILE", "/etc/ld.so.conf", 0);
    setenv("ANDROID_ROOT", "/system", 1);
    setenv("ANDROID_DATA", "/data", 1);
    setenv("ANDROID_STORAGE", "/storage", 1);
    setenv("EXTERNAL_STORAGE", "/sdcard", 1);
    setenv("TMPDIR", "/tmp", 1);
    setenv("HOME", "/root", 1);
    setenv("TERM", "linux", 1);
    setenv("LANG", "C.UTF-8", 1);
    setenv("LC_ALL", "C.UTF-8", 1);
    setenv("SHELL", "/system/bin/sh", 1);
    setenv("USER", "root", 1);
    setenv("LOGNAME", "root", 1);
    setenv("ADB_MDNS", "0", 1);
    setenv("ANDROID_SOCKET_adbd", "0", 1);

    ensure_dir("/dev", 0755);
    ensure_dir("/proc", 0555);
    ensure_dir("/sys", 0555);
    ensure_dir("/sys/fs", 0755);
    ensure_dir("/sys/fs/selinux", 0755);
    ensure_dir("/tmp", 01777);
    ensure_dir("/run", 0755);
    ensure_dir("/mnt", 0755);
    ensure_dir("/data", 0755);
    ensure_dir("/firmware", 0755);
    ensure_dir("/dsp", 0755);
    ensure_dir("/persist", 0755);
    ensure_dir("/service.d", 0755);
    ensure_dir("/vendor", 0755);
    ensure_dir("/vendor/lib", 0755);
    ensure_dir("/lib", 0755);
    ensure_dir("/lib/modules", 0755);
    ensure_dir("/lib/modules/4.9.193-perf", 0755);

    setup_stdio();
    log_info("static init start");

    mount_one("devtmpfs", "/dev", "devtmpfs", 0, "", true);
    mount_one("proc", "/proc", "proc", 0, "", false);
    mount_one("sysfs", "/sys", "sysfs", 0, "", false);
    mount_one("selinuxfs", "/sys/fs/selinux", "selinuxfs", 0, "", true);
    mount_one("tmpfs", "/tmp", "tmpfs", 0, "mode=1777,nosuid,nodev", true);
    mount_one("tmpfs", "/run", "tmpfs", 0, "mode=0755,nosuid,nodev", true);
    ensure_node("/dev/console", S_IFCHR | 0600, makedev(5, 1));
    ensure_node("/dev/ttyMSM0", S_IFCHR | 0600, makedev(4, 64));
    ensure_node("/dev/null", S_IFCHR | 0666, makedev(1, 3));
    ensure_node("/dev/kmsg", S_IFCHR | 0600, makedev(1, 11));
    ensure_dir("/dev/pts", 0755);
    ensure_node("/dev/ptmx", S_IFCHR | 0666, makedev(5, 2));
    ensure_node("/dev/tty", S_IFCHR | 0666, makedev(5, 0));
    ensure_node("/dev/random", S_IFCHR | 0666, makedev(1, 8));
    ensure_node("/dev/urandom", S_IFCHR | 0666, makedev(1, 9));
    mount_one("devpts", "/dev/pts", "devpts", 0, "mode=0620,gid=5", true);
    ensure_dir("/dev/block", 0755);
    start_ueventd();
    if (!wait_for_path("/dev/block/mmcblk0p57", 100, 100000)) {
        log_warn("block node /dev/block/mmcblk0p57 not ready");
    }
    if (!wait_for_path("/dev/ttyMSM0", 50, 100000)) {
        log_warn("tty node /dev/ttyMSM0 not ready");
    }
    fix_core_fs_permissions();

    mount_stock_support_partitions();
    bool data_mounted = mount_android_partition("/dev/block/mmcblk0p57", "/data", false);
    if (data_mounted) {
        mount_onux_dirs_if_available();
    } else {
        log_warn("/data mount failed, skip /data/onux dirs");
    }
    expose_ramdisk_firmware();

    ensure_dir("/sbin", 0755);
    ensure_dir("/system", 0755);
    ensure_dir("/system/bin", 0755);
    ensure_dir("/system/lib", 0755);
    symlink_force("/lib/modules/4.9.193-perf", "/vendor/lib/modules");
    symlink_force("/lib/modules/4.9.193-perf", "/system/lib/modules");
    install_busybox_applets();
    start_service_scripts();
    start_su_server();

    start_usb_stack();
    log_info("device: XTC Z8A msm8937 armv7");

    start_console_shell_if_available();
    try_exec_real_init();
    for (;;) {
        pause();
        reap_children_nonblocking();
    }
}
