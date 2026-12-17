#define _GNU_SOURCE
#include "gl_shell.h"

#include "gl_log.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#ifndef SHELL_PATH
#define SHELL_PATH "/system/bin/sh"
#endif
#define ROOT_PATH                                                                                \
    "/sbin:/system/sbin:/product/bin:/apex/com.android.runtime/bin:/system_ext/bin:"             \
    "/system/bin:/system/xbin:/odm/bin:/vendor/bin:/vendor/xbin"

#define SU_PATH "/data/local/tmp/su"
#define SU_SHADOW_ROOT "/data/local/tmp/.ghostlock"
#define SU_SHADOW_DIR SU_SHADOW_ROOT "/bin"
#define SU_STASH_DIR SU_SHADOW_ROOT "/orig"

int gl_shell_invoked_as_su(const char *argv0) {
    if (!argv0)
        return 0;
    const char *slash = strrchr(argv0, '/');
    return !strcmp(slash ? slash + 1 : argv0, "su");
}

static int copy_executable(const char *from, const char *to) {
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return 0;
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (out < 0) {
        close(in);
        return 0;
    }
    char buffer[65536];
    ssize_t got;
    int ok = 1;
    while ((got = read(in, buffer, sizeof(buffer))) > 0) {
        for (ssize_t done = 0; done < got;) {
            ssize_t put = write(out, buffer + done, (size_t)(got - done));
            if (put <= 0) {
                ok = 0;
                break;
            }
            done += put;
        }
        if (!ok)
            break;
    }
    if (got < 0)
        ok = 0;
    close(in);
    if (close(out) && ok)
        ok = 0;
    if (!ok)
        unlink(to);
    return ok;
}

int gl_shell_install_su_at(const char *executable, const char *target) {
    if (!executable || !target || !*executable || !*target)
        return 0;
    if (!strcmp(executable, target))
        return 1;
    unlink(target);
    if (!symlink(executable, target) || !link(executable, target) ||
        copy_executable(executable, target)) {
        chmod(target, 0755);
        return 1;
    }
    return 0;
}

const char *gl_shell_install_su(void) {
    char self[256];
    ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (length <= 0)
        return NULL;
    self[length] = 0;
    return gl_shell_install_su_at(self, SU_PATH) ? SU_PATH : NULL;
}

static int is_directory(const char *path) {
    struct stat info;
    return !stat(path, &info) && S_ISDIR(info.st_mode);
}

static int same_file(const char *first, const char *second) {
    struct stat a, b;
    if (stat(first, &a) || stat(second, &b))
        return 0;
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

static int is_mount_point(const char *path) {
    char parent[320];
    struct stat here, above;
    snprintf(parent, sizeof(parent), "%s/..", path);
    if (stat(path, &here) || stat(parent, &above))
        return 0;
    return here.st_dev != above.st_dev;
}

static int su_reachable_at(const char *directory, char *out, size_t out_size) {
    char candidate[320];
    snprintf(candidate, sizeof(candidate), "%s/su", directory);
    if (!same_file(candidate, SU_PATH))
        return 0;
    snprintf(out, out_size, "%s", candidate);
    return 1;
}

static void shadow_name(const char *directory, char *out, size_t out_size) {
    size_t used = 0;
    for (const char *p = directory; *p && used + 1 < out_size; p++) {
        if (*p == '/') {
            if (used)
                out[used++] = '_';
            continue;
        }
        out[used++] = *p;
    }
    out[used] = 0;
}

static void mirror_directory(const char *from, const char *into) {
    DIR *handle = opendir(from);
    if (!handle)
        return;
    struct dirent *entry;
    while ((entry = readdir(handle))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..") ||
            !strcmp(entry->d_name, "su"))
            continue;
        char source[512], mirrored[512];
        snprintf(source, sizeof(source), "%s/%s", from, entry->d_name);
        snprintf(mirrored, sizeof(mirrored), "%s/%s", into, entry->d_name);
        unlink(mirrored);
        symlink(source, mirrored);
    }
    closedir(handle);
}

static int shadow_bind_su(const char *directory, char *out, size_t out_size, char *detail,
                          size_t detail_size) {
    char name[64], stash[320], shadow[320], su_link[352];
    shadow_name(directory, name, sizeof(name));
    snprintf(stash, sizeof(stash), "%s/%s", SU_STASH_DIR, name);
    snprintf(shadow, sizeof(shadow), "%s/%s", SU_SHADOW_DIR, name);
    mkdir(SU_SHADOW_ROOT, 0755);
    mkdir(SU_STASH_DIR, 0755);
    mkdir(SU_SHADOW_DIR, 0755);
    chmod(SU_SHADOW_ROOT, 0755);
    chmod(SU_STASH_DIR, 0755);
    chmod(SU_SHADOW_DIR, 0755);
    if ((mkdir(stash, 0755) && errno != EEXIST) || (mkdir(shadow, 0755) && errno != EEXIST)) {
        snprintf(detail, detail_size, "%s cannot be staged errno=%d", directory, errno);
        return 0;
    }
    chmod(stash, 0755);
    chmod(shadow, 0755);
    if (!is_mount_point(stash) && mount(directory, stash, NULL, MS_BIND, NULL)) {
        snprintf(detail, detail_size, "%s could not be stashed errno=%d", directory, errno);
        return 0;
    }
    mirror_directory(stash, shadow);
    snprintf(su_link, sizeof(su_link), "%s/su", shadow);
    unlink(su_link);
    if (symlink(SU_PATH, su_link)) {
        snprintf(detail, detail_size, "%s/su link failed errno=%d", shadow, errno);
        return 0;
    }
    if (mount(shadow, directory, NULL, MS_BIND, NULL)) {
        snprintf(detail, detail_size, "%s bind mount failed errno=%d", directory, errno);
        return 0;
    }
    if (!su_reachable_at(directory, out, out_size)) {
        umount2(directory, MNT_DETACH);
        snprintf(detail, detail_size, "%s bind mount did not take effect", directory);
        return 0;
    }
    return 1;
}

const char *gl_shell_bind_su(char *detail, size_t detail_size) {
    static const char *const targets[] = {"/system/xbin",    "/sbin",      "/system/sbin",
                                           "/product/bin",    "/system_ext/bin",
                                           "/odm/bin",        "/vendor/bin"};
    static char bound[352];
    char why[192] = {0};
    if (detail && detail_size)
        detail[0] = 0;
    if (access(SU_PATH, X_OK)) {
        if (detail && detail_size)
            snprintf(detail, detail_size, "%s is not executable errno=%d", SU_PATH, errno);
        return NULL;
    }
    for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        if (!is_directory(targets[i]))
            continue;
        if (su_reachable_at(targets[i], bound, sizeof(bound)))
            return bound;
        if (shadow_bind_su(targets[i], bound, sizeof(bound), why, sizeof(why)))
            return bound;
        if (detail && detail_size && why[0])
            snprintf(detail, detail_size, "%s", why);
    }
    if (detail && detail_size && !detail[0])
        snprintf(detail, detail_size, "no directory on the default PATH could be shadowed");
    return NULL;
}

static void device_name(char *out, size_t out_size) {
#ifdef __ANDROID__
    char value[PROP_VALUE_MAX] = {0};
    if (__system_property_get("ro.product.device", value) > 0) {
        snprintf(out, out_size, "%s", value);
        return;
    }
#endif
    snprintf(out, out_size, "android");
}

static void write_shell_rc(void) {
    char device[64];
    device_name(device, sizeof(device));
    int fd = open(GL_SHELL_RC, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    dprintf(fd,
            "[ -f /system/etc/mkshrc ] && . /system/etc/mkshrc\n"
            "PS1='root@%s:${PWD:-?} # '\n",
            device);
    close(fd);
}

long gl_shell_read_request(int client_fd, char *payload, size_t payload_size, int *passed,
                              unsigned *passed_count) {
    *passed_count = 0;
    if (!payload_size)
        return -1;
    struct iovec iov = {payload, payload_size - 1};
    union {
        struct cmsghdr align;
        char buffer[CMSG_SPACE(sizeof(int) * 3)];
    } control;
    memset(&control, 0, sizeof(control));
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control.buffer;
    message.msg_controllen = sizeof(control.buffer);

    ssize_t got = recvmsg(client_fd, &message, 0);
    if (got <= 0)
        return got == 0 ? 0 : -1;
    for (struct cmsghdr *header = CMSG_FIRSTHDR(&message); header;
         header = CMSG_NXTHDR(&message, header)) {
        if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS)
            continue;
        unsigned count = (unsigned)((header->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        if (count > 3)
            count = 3;
        memcpy(passed, CMSG_DATA(header), count * sizeof(int));
        *passed_count = count;
    }
    payload[got] = 0;
    return (long)got;
}

void gl_shell_become_root(void) {
    if (getuid() == 0 || geteuid() == 0) {
        setgroups(0, NULL);
        setresgid(0, 0, 0);
        setresuid(0, 0, 0);
    }
}

void gl_shell_set_env(void) {
    gl_shell_become_root();
    write_shell_rc();
    char device[64];
    device_name(device, sizeof(device));
    char ps1[160];
    snprintf(ps1, sizeof(ps1), "root@%s:${PWD:-?} # ", device);
    setenv("PATH", ROOT_PATH, 1);
    setenv("HOME", "/data/local/tmp", 1);
    setenv("USER", "root", 1);
    setenv("LOGNAME", "root", 1);
    setenv("PS1", ps1, 1);
    setenv("ENV", GL_SHELL_RC, 1);
}

static void exec_shell(void) {
    gl_shell_set_env();
    execl(SHELL_PATH, "sh", "-i", (char *)NULL);
    bad("cannot exec %s, %s", SHELL_PATH, strerror(errno));
    _exit(127);
}

int gl_shell_bind_listener(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(s, 4) < 0) {
        close(s);
        return -1;
    }
    return s;
}

static int open_pty_master(char *slave, size_t slave_size) {
    int master = open("/dev/ptmx", O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master < 0)
        return -1;
    if (grantpt(master) || unlockpt(master) || ptsname_r(master, slave, slave_size)) {
        close(master);
        return -1;
    }
    return master;
}

static void exec_shell_on(int fd) {
    dup2(fd, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2)
        close(fd);
    gl_shell_set_env();
    execl(SHELL_PATH, "sh", (char *)NULL);
    _exit(127);
}

static void pump_pty(int sock, int master) {
    char buffer[4096];
    for (;;) {
        struct pollfd waiting[2];
        waiting[0].fd = sock;
        waiting[0].events = POLLIN;
        waiting[0].revents = 0;
        waiting[1].fd = master;
        waiting[1].events = POLLIN;
        waiting[1].revents = 0;
        if (poll(waiting, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        if (waiting[0].revents & POLLIN) {
            ssize_t n = read(sock, buffer, sizeof(buffer));
            if (n <= 0 || write(master, buffer, (size_t)n) != n)
                return;
        }
        if (waiting[1].revents & POLLIN) {
            ssize_t n = read(master, buffer, sizeof(buffer));
            if (n <= 0 || write(sock, buffer, (size_t)n) != n)
                return;
        }
        if ((waiting[0].revents | waiting[1].revents) & (POLLHUP | POLLERR | POLLNVAL))
            return;
    }
}

void gl_shell_serve_socket(int client_fd, int raw, const struct winsize *ws) {
    if (raw)
        exec_shell_on(client_fd);

    char slave[128];
    int master = open_pty_master(slave, sizeof(slave));
    if (master < 0)
        exec_shell_on(client_fd);

    if (ws)
        ioctl(master, TIOCSWINSZ, ws);

    signal(SIGCHLD, SIG_DFL);
    pid_t shell = fork();
    if (shell == 0) {
        close(master);
        setsid();
        int slave_fd = open(slave, O_RDWR | O_NOCTTY);
        if (slave_fd < 0)
            _exit(126);
        if (ioctl(slave_fd, TIOCSCTTY, 0))
            ioctl(slave_fd, TIOCSCTTY, 1);
        dup2(slave_fd, 0);
        dup2(slave_fd, 1);
        dup2(slave_fd, 2);
        if (slave_fd > 2)
            close(slave_fd);
        if (client_fd > 2)
            close(client_fd);
        setenv("TERM", "xterm-256color", 0);
        exec_shell();
    }
    if (shell > 0) {
        pump_pty(client_fd, master);
        kill(shell, SIGHUP);
        while (waitpid(shell, NULL, 0) < 0 && errno == EINTR)
            ;
    }
    close(master);
}

void gl_shell_unique_comm(char *out, size_t out_size) {
    snprintf(out, out_size, "glsu%d", (int)getpid());
}

int gl_shell_patch_request(int socket_fd, const char *comm) {
    char payload[32];
    size_t length = strlen(comm);
    if (length > sizeof(payload) - 2)
        length = sizeof(payload) - 2;
    payload[0] = GL_PATCH_REQUEST;
    memcpy(payload + 1, comm, length);
    if (write(socket_fd, payload, length + 1) != (ssize_t)(length + 1))
        return -1;
    unsigned char status = 0;
    if (read(socket_fd, &status, 1) != 1)
        return -1;
    return (int)status;
}

void gl_shell_exec_shell(void) {
    gl_shell_set_env();
    execl(SHELL_PATH, "sh", "-i", (char *)NULL);
    bad("cannot exec %s, %s", SHELL_PATH, strerror(errno));
}

const char *gl_shell_write_menu(void) {
    static const char menu[] =
        "#!/system/bin/sh\n"
        "\n"
        "pause_menu() {\n"
        "    echo\n"
        "    echo \"Press Enter to return to the menu...\"\n"
        "    read dummy\n"
        "}\n"
        "\n"
        "while true; do\n"
        "    clear\n"
        "    echo \"========================================\"\n"
        "    echo \"         FireTV Utility Menu\"\n"
        "    echo \"========================================\"\n"
        "    echo\n"
        "    echo \"1) Disable OTA firmware updates\"\n"
        "    echo \"2) Disable Amazon app blacklist\"\n"
        "    echo \"3) Remove app protection\"\n"
        "    echo \"4) List disabled apps\"\n"
        "    echo \"5) Set custom launcher (have launcher already installed)\"\n"
        "    echo \"6) Restore Amazon launcher\"\n"
        "    echo \"7) Exit\"\n"
        "    echo\n"
        "    printf \"Select an option: \"\n"
        "    read choice\n"
        "    echo\n"
        "    case \"$choice\" in\n"
        "        1)\n"
        "            echo \"[*] Disabling OTA firmware updates...\"\n"
        "            pm disable-user com.amazon.device.software.ota\n"
        "            pm clear com.amazon.device.software.ota\n"
        "            pm disable-user com.amazon.device.software.ota.override\n"
        "            sync\n"
        "            echo \"[+] OTA firmware updates disabled.\"\n"
        "            pause_menu\n"
        "            ;;\n"
        "        2)\n"
        "            echo \"[*] Disabling Amazon app blacklist...\"\n"
        "            pm disable-user com.amazon.adep\n"
        "            pm clear com.amazon.adep\n"
        "            sync\n"
        "            echo \"[+] Amazon app blacklist disabled.\"\n"
        "            pause_menu\n"
        "            ;;\n"
        "        3)\n"
        "            echo \"[*] Removing app protection...\"\n"
        "            pm disable-user com.fireos.arcus.proxy\n"
        "            pm clear com.fireos.arcus.proxy\n"
        "            echo '<?xml version=\\\"1.0\\\" encoding=\\\"utf-8\\\" standalone=\\\"yes\\\" ?><map><set name=\\\"DenyListKeyPackages\\\"></set></map>' \\\n"
        "                > /data/system/PackageManagerDenyList\n"
        "            sync\n"
        "            echo \"[+] App protection configuration updated.\"\n"
        "            pause_menu\n"
        "            ;;\n"
        "        4)\n"
        "            echo \"[*] Disabled applications:\"\n"
        "            echo\n"
        "            pm list packages -d\n"
        "            pause_menu\n"
        "            ;;\n"
        "        5)\n"
        "            echo \"[*] Switching away from Amazon launcher...\"\n"
        "            pm disable-user com.amazon.firehomestarter\n"
        "            pm enable com.amazon.tv.launcher\n"
        "            pm disable com.amazon.tv.launcher/.ui.HomeActivity_vNext\n"
        "            pm clear com.amazon.tv.livetv\n"
        "            sync\n"
        "            echo \"[+] Amazon launcher configuration changed.\"\n"
        "            echo\n"
        "            echo \"Your installed custom launcher should now be available.\"\n"
        "            pause_menu\n"
        "            ;;\n"
        "        6)\n"
        "            echo \"[*] Restoring Amazon launcher...\"\n"
        "            pm enable com.amazon.firehomestarter\n"
        "            pm disable com.amazon.tv.launcher\n"
        "            pm enable com.amazon.tv.launcher\n"
        "            sync\n"
        "            echo \"[+] Amazon launcher restored.\"\n"
        "            pause_menu\n"
        "            ;;\n"
        "        7)\n"
        "            echo \"Exiting.\"\n"
        "            sync\n"
        "            exit 0\n"
        "            ;;\n"
        "        *)\n"
        "            echo \"Invalid selection: $choice\"\n"
        "            pause_menu\n"
        "            ;;\n"
        "    esac\n"
        "done\n";

    int fd = open(GL_MENU_SCRIPT, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (fd < 0)
        return NULL;
    if (write(fd, menu, sizeof(menu) - 1) != (ssize_t)(sizeof(menu) - 1)) {
        close(fd);
        return NULL;
    }
    close(fd);
    chmod(GL_MENU_SCRIPT, 0755);
    return GL_MENU_SCRIPT;
}

void gl_shell_exec_menu(void) {
    gl_shell_set_env();
    execl(SHELL_PATH, "sh", GL_MENU_SCRIPT, (char *)NULL);
    bad("cannot exec %s, %s", GL_MENU_SCRIPT, strerror(errno));
}

void gl_shell_exec_command(int count, char **words) {
    char command[4096];
    size_t used = 0;
    for (int i = 0; i < count; i++) {
        size_t length = strlen(words[i]);
        if (used + length + 2 >= sizeof(command))
            break;
        if (i)
            command[used++] = ' ';
        memcpy(command + used, words[i], length);
        used += length;
    }
    command[used] = 0;
    gl_shell_set_env();
    execl(SHELL_PATH, "sh", "-c", command, (char *)NULL);
    bad("cannot exec %s, %s", SHELL_PATH, strerror(errno));
}

int gl_shell_run_here(void) {
    int terminal = isatty(0) ? 0 : (isatty(1) ? 1 : -1);
    struct sigaction ignore, previous_int, previous_quit, previous_tstp, previous_ttou;
    memset(&ignore, 0, sizeof(ignore));
    ignore.sa_handler = SIG_IGN;
    sigaction(SIGINT, &ignore, &previous_int);
    sigaction(SIGQUIT, &ignore, &previous_quit);
    sigaction(SIGTSTP, &ignore, &previous_tstp);
    sigaction(SIGTTOU, &ignore, &previous_ttou);

    pid_t shell = fork();
    if (shell < 0) {
        bad("cannot fork a root shell, %s", strerror(errno));
        sigaction(SIGINT, &previous_int, NULL);
        sigaction(SIGQUIT, &previous_quit, NULL);
        sigaction(SIGTSTP, &previous_tstp, NULL);
        sigaction(SIGTTOU, &previous_ttou, NULL);
        return -1;
    }
    if (shell == 0) {
        sigaction(SIGINT, &previous_int, NULL);
        sigaction(SIGQUIT, &previous_quit, NULL);
        sigaction(SIGTSTP, &previous_tstp, NULL);
        sigaction(SIGTTOU, &previous_ttou, NULL);
        if (terminal >= 0) {
            setpgid(0, 0);
            tcsetpgrp(terminal, getpgrp());
        }
        exec_shell();
    }

    pid_t shell_group = shell;
    if (terminal >= 0) {
        setpgid(shell, shell);
        tcsetpgrp(terminal, shell_group);
    }
    int status = 0;
    while (waitpid(shell, &status, 0) < 0 && errno == EINTR)
        ;
    if (terminal >= 0)
        tcsetpgrp(terminal, getpgrp());
    sigaction(SIGINT, &previous_int, NULL);
    sigaction(SIGQUIT, &previous_quit, NULL);
    sigaction(SIGTSTP, &previous_tstp, NULL);
    sigaction(SIGTTOU, &previous_ttou, NULL);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

int gl_shell_request(int socket_fd) {
    int terminal[3] = {0, 1, 2};
    char request = GL_SHELL_REQUEST;
    struct iovec iov = {&request, 1};
    union {
        struct cmsghdr align;
        char buffer[CMSG_SPACE(sizeof(terminal))];
    } control;
    memset(&control, 0, sizeof(control));
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control.buffer;
    message.msg_controllen = CMSG_SPACE(sizeof(terminal));
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(terminal));
    memcpy(CMSG_DATA(header), terminal, sizeof(terminal));

    if (sendmsg(socket_fd, &message, 0) != 1) {
        bad("cannot ask the daemon for a shell, %s", strerror(errno));
        return -1;
    }
    unsigned char status = 0;
    ssize_t got = read(socket_fd, &status, 1);
    if (got != 1) {
        bad("daemon closed the shell session");
        return -1;
    }
    return (int)status;
}

int gl_shell_relay(int socket_fd) {
    int tin = isatty(0) ? 0 : -1;
    int tout = isatty(1) ? 1 : (isatty(2) ? 2 : -1);

    unsigned char request[1 + sizeof(struct winsize)];
    request[0] = GL_RELAY_REQUEST;
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    if (tout >= 0)
        ioctl(tout, TIOCGWINSZ, &ws);
    memcpy(request + 1, &ws, sizeof(ws));
    if (write(socket_fd, request, sizeof(request)) != (ssize_t)sizeof(request)) {
        bad("cannot ask the daemon for a shell, %s", strerror(errno));
        return -1;
    }

    struct termios saved, raw;
    int cooked = tin >= 0 && tcgetattr(tin, &saved) == 0;
    if (cooked) {
        raw = saved;
        cfmakeraw(&raw);
        tcsetattr(tin, TCSANOW, &raw);
    }

    char buffer[4096];
    for (;;) {
        struct pollfd waiting[2];
        int count = 0;
        int sock_i = count;
        waiting[count].fd = socket_fd;
        waiting[count].events = POLLIN;
        waiting[count].revents = 0;
        count++;
        int tin_i = -1;
        if (tin >= 0) {
            tin_i = count;
            waiting[count].fd = tin;
            waiting[count].events = POLLIN;
            waiting[count].revents = 0;
            count++;
        }
        if (poll(waiting, (nfds_t)count, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (waiting[sock_i].revents & POLLIN) {
            ssize_t n = read(socket_fd, buffer, sizeof(buffer));
            if (n <= 0)
                break;
            if (tout >= 0 && write(tout, buffer, (size_t)n) != n)
                break;
        }
        if (tin_i >= 0 && (waiting[tin_i].revents & POLLIN)) {
            ssize_t n = read(tin, buffer, sizeof(buffer));
            if (n <= 0)
                break;
            if (write(socket_fd, buffer, (size_t)n) != n)
                break;
        }
        if (waiting[sock_i].revents & (POLLHUP | POLLERR | POLLNVAL))
            break;
    }

    if (cooked)
        tcsetattr(tin, TCSANOW, &saved);
    return 0;
}

int gl_shell_command(int socket_fd, int count, char **words) {
    char payload[4096];
    size_t used = 0;
    payload[used++] = GL_COMMAND_REQUEST;
    for (int i = 0; i < count; i++) {
        size_t length = strlen(words[i]);
        if (used + length + 2 >= sizeof(payload))
            break;
        if (i)
            payload[used++] = ' ';
        memcpy(payload + used, words[i], length);
        used += length;
    }
    int terminal[3] = {0, 1, 2};
    struct iovec iov = {payload, used};
    union {
        struct cmsghdr align;
        char buffer[CMSG_SPACE(sizeof(terminal))];
    } control;
    memset(&control, 0, sizeof(control));
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control.buffer;
    message.msg_controllen = CMSG_SPACE(sizeof(terminal));
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(terminal));
    memcpy(CMSG_DATA(header), terminal, sizeof(terminal));

    if (sendmsg(socket_fd, &message, 0) != (ssize_t)used) {
        bad("cannot hand the command to the daemon, %s", strerror(errno));
        return -1;
    }
    unsigned char status = 0;
    if (read(socket_fd, &status, 1) != 1) {
        bad("daemon closed the command session");
        return -1;
    }
    return (int)status;
}

int gl_shell_serve_command(int client_fd, const char *command, const int *passed,
                              unsigned passed_count) {
    if (passed_count < 1 || !command || !*command)
        return -1;
    pid_t child = fork();
    if (child < 0)
        return -1;
    if (child == 0) {
        for (unsigned i = 0; i < 3; i++)
            dup2(passed[i < passed_count ? i : 0], (int)i);
        for (unsigned i = 0; i < passed_count; i++)
            if (passed[i] > 2)
                close(passed[i]);
        if (client_fd > 2)
            close(client_fd);
        gl_shell_set_env();
        execl(SHELL_PATH, "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR)
        ;
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    unsigned char reply = (unsigned char)code;
    if (write(client_fd, &reply, 1) != 1)
        return code;
    return code;
}

int gl_shell_serve(int client_fd, const int *passed, unsigned passed_count) {
    if (passed_count < 1)
        return -1;
    pid_t shell = fork();
    if (shell < 0)
        return -1;
    if (shell == 0) {
        for (unsigned i = 0; i < 3; i++)
            dup2(passed[i < passed_count ? i : 0], (int)i);
        for (unsigned i = 0; i < passed_count; i++)
            if (passed[i] > 2)
                close(passed[i]);
        if (client_fd > 2)
            close(client_fd);
        if (setsid() >= 0 && ioctl(0, TIOCSCTTY, 0))
            ioctl(0, TIOCSCTTY, 1);
        exec_shell();
    }
    int status = 0;
    while (waitpid(shell, &status, 0) < 0 && errno == EINTR)
        ;
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    unsigned char reply = (unsigned char)code;
    if (write(client_fd, &reply, 1) != 1)
        return code;
    return code;
}
