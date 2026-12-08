#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/input.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

/* Host relay for native x86-64 applications. DevicePolicy independently denies
 * every evdev minor. CONTINUE is not, and must not become, a pathname ACL. */
enum { MAX_FDS = 48, MAX_NODE_PATH = 64 };

struct grant {
    int fd;
    int mode;
};

static void fail(const char *what)
{
    perror(what);
    exit(1);
}

static int send_fd(int socket, int fd)
{
    char tag = 'L';
    struct iovec vec = { .iov_base = &tag, .iov_len = sizeof(tag) };
    union { struct cmsghdr align; char data[CMSG_SPACE(sizeof(int))]; } control = {0};
    struct msghdr msg = { .msg_iov = &vec, .msg_iovlen = 1,
                          .msg_control = control.data, .msg_controllen = sizeof(control.data) };
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(fd));
    memcpy(CMSG_DATA(cmsg), &fd, sizeof(fd));
    return sendmsg(socket, &msg, MSG_NOSIGNAL);
}

static size_t receive_grants(int socket, char tag, struct grant *grants, size_t limit)
{
    char actual;
    struct iovec vec = { .iov_base = &actual, .iov_len = sizeof(actual) };
    union { struct cmsghdr align; char data[CMSG_SPACE(MAX_FDS * sizeof(int))]; } control = {0};
    struct msghdr msg = { .msg_iov = &vec, .msg_iovlen = 1,
                          .msg_control = control.data, .msg_controllen = sizeof(control.data) };
    if (recvmsg(socket, &msg, MSG_CMSG_CLOEXEC) != 1 || actual != tag ||
        (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) {
        errno = EPROTO;
        fail("lease descriptor message");
    }
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    if (!cmsg || CMSG_NXTHDR(&msg, cmsg) || cmsg->cmsg_level != SOL_SOCKET ||
        cmsg->cmsg_type != SCM_RIGHTS || cmsg->cmsg_len < CMSG_LEN(sizeof(int)) ||
        (cmsg->cmsg_len - CMSG_LEN(0)) % sizeof(int)) {
        errno = EPROTO;
        fail("lease descriptor control data");
    }
    size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    if (count > limit) {
        errno = EPROTO;
        fail("too many lease descriptors");
    }
    for (size_t i = 0; i < count; ++i) {
        memcpy(&grants[i].fd, CMSG_DATA(cmsg) + i * sizeof(int), sizeof(int));
        if ((grants[i].mode = fcntl(grants[i].fd, F_GETFL)) < 0)
            fail("descriptor flags");
    }
    return count;
}

static void authenticate(int fd, const char *pid, const char *uid)
{
    struct ucred peer;
    socklen_t len = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) ||
        peer.pid != strtol(pid, NULL, 10) || peer.uid != strtoul(uid, NULL, 10)) {
        errno = EPERM;
        fail("lease supervisor credentials");
    }
}

static void verify_grants(const char *path, const struct grant *grants, size_t count)
{
    struct stat expected, actual;
    if (lstat(path, &expected) || !S_ISCHR(expected.st_mode))
        fail("lease metadata inode");
    int direct = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (direct >= 0) {
        close(direct);
        errno = EPERM;
        fail("unsafe scope permits a direct evdev open");
    }
    if (errno != EPERM && errno != EACCES)
        fail("could not verify raw evdev denial");
    for (size_t i = 0; i < count; ++i) {
        struct input_id id;
        if (fstat(grants[i].fd, &actual) || !S_ISCHR(actual.st_mode) ||
            actual.st_dev != expected.st_dev || actual.st_rdev != expected.st_rdev ||
            actual.st_ino != expected.st_ino || ioctl(grants[i].fd, EVIOCGID, &id) < 0) {
            errno = ENODEV;
            fail("lease grant does not match the live metadata inode");
        }
    }
}

static int filter(void)
{
    struct sock_filter code[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, 0x40000000, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_open, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat2, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF),
    };
    struct sock_fprog program = { .len = sizeof(code) / sizeof(*code), .filter = code };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
        fail("no-new-privileges");
    int fd = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_NEW_LISTENER, &program);
    if (fd < 0)
        fail("seccomp listener");
    return fd;
}

static ssize_t remote_read(pid_t pid, uint64_t address, void *dest, size_t length)
{
    struct iovec local = { .iov_base = dest, .iov_len = length };
    struct iovec remote = { .iov_base = (void *)(uintptr_t)address, .iov_len = length };
    return process_vm_readv(pid, &local, 1, &remote, 1, 0);
}

static void serve_open(int listener, const struct seccomp_notif *request, const char *path,
                       struct grant *grants, size_t count)
{
    struct seccomp_notif_resp response = { .id = request->id };
    const unsigned path_arg = request->data.nr == SYS_open ? 0 : 1;
    char from_target[MAX_NODE_PATH];
    size_t length = strlen(path) + 1;
    ssize_t size = remote_read(request->pid, request->data.args[path_arg], from_target, length);
    if (size != (ssize_t)length || memcmp(path, from_target, length)) {
        /* Path unreadable or different. The kernel policy still denies evdev. */
        static unsigned reports;
        if (size < 0 && errno == EPERM && reports++ < 10)
            fprintf(stderr, "cannot inspect open from pid=%u: EPERM\n", request->pid);
        response.flags = SECCOMP_USER_NOTIF_FLAG_CONTINUE;
    } else {
        uint64_t flags = request->data.args[path_arg + 1];
        if (request->data.nr == SYS_openat2) {
            response.error = -EOPNOTSUPP;
        } else if (flags & (O_PATH | O_CREAT | O_TRUNC | O_DIRECTORY | O_APPEND) ||
                   (flags & O_ACCMODE) == O_WRONLY) {
            response.error = -EACCES;
        } else {
            const int mode = flags & (O_ACCMODE | O_NONBLOCK);
            response.error = -EMFILE;
            for (size_t i = 0; i < count; ++i) {
                if (grants[i].fd < 0 || (grants[i].mode & (O_ACCMODE | O_NONBLOCK)) != mode)
                    continue;
                struct input_id id;
                if (ioctl(grants[i].fd, EVIOCGID, &id) < 0) {
                    response.error = -ENODEV;
                    break;
                }
                struct seccomp_notif_addfd inject = {
                    .id = request->id, .flags = SECCOMP_ADDFD_FLAG_SEND,
                    .srcfd = grants[i].fd, .newfd_flags = flags & O_CLOEXEC,
                };
                int fd = ioctl(listener, SECCOMP_IOCTL_NOTIF_ADDFD, &inject);
                if (fd >= 0) {
                    close(grants[i].fd);
                    grants[i].fd = -1;
                    fprintf(stderr, "GRANTED pid=%u mode=%d fd=%d\n", request->pid, mode, fd);
                    return;
                }
                if (errno == ENOENT)
                    return;
                response.error = -errno;
                break;
            }
            fprintf(stderr, "DENIED exact evdev open pid=%u errno=%d\n", request->pid, -response.error);
        }
    }
    if (ioctl(listener, SECCOMP_IOCTL_NOTIF_SEND, &response) < 0 && errno != ENOENT)
        fail("seccomp response");
}

static void child_exec(int socket, char **argv)
{
    int listener = filter();
    if (send_fd(socket, listener) != 1)
        fail("send listener");
    close(listener);
    close(socket);
    execv(argv[0], argv);
    fail("exec target");
}

int main(int argc, char **argv)
{
    /* relay ABSTRACT_SOCKET SUPERVISOR_PID SUPERVISOR_UID /dev/input/eventN EXEC [ARGS...] */
    const char prefix[] = "/dev/input/event";
    if (argc < 6 || argv[5][0] != '/' || strncmp(argv[4], prefix, sizeof(prefix) - 1) ||
        strlen(argv[4]) < sizeof(prefix) || strlen(argv[4]) >= MAX_NODE_PATH ||
        strspn(argv[4] + sizeof(prefix) - 1, "0123456789") != strlen(argv[4]) - sizeof(prefix) + 1)
        return 2;
    int control = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (control < 0)
        fail("lease socket");
    struct sockaddr_un authority = { .sun_family = AF_UNIX };
    size_t length = strlen(argv[1]);
    if (!length || length >= sizeof(authority.sun_path) - 1)
        return 2;
    memcpy(authority.sun_path + 1, argv[1], length);
    if (connect(control, (struct sockaddr *)&authority, offsetof(struct sockaddr_un, sun_path) + length + 1))
        fail("connect lease");
    authenticate(control, argv[2], argv[3]);
    struct grant grants[MAX_FDS];
    size_t count = receive_grants(control, 'G', grants, MAX_FDS);
    if (count != MAX_FDS) {
        errno = EPROTO;
        fail("incomplete controller descriptor pool");
    }
    struct grant watch;
    receive_grants(control, 'W', &watch, 1);
    verify_grants(argv[4], grants, count);

    int private[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, private))
        fail("listener socketpair");
    /* Wine helpers can daemonize. Keep orphaned descendants underneath this
     * relay so Yama's normal ancestor-only memory inspection still applies. */
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0))
        fail("relay child subreaper");
    sigset_t child_signal, previous_mask;
    sigemptyset(&child_signal);
    sigaddset(&child_signal, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &child_signal, &previous_mask))
        fail("block relay SIGCHLD");
    pid_t child = fork();
    if (child < 0)
        fail("fork target");
    if (!child) {
        if (sigprocmask(SIG_SETMASK, &previous_mask, NULL))
            fail("restore target signal mask");
        close(private[0]);
        close(control);
        close(watch.fd);
        for (size_t i = 0; i < count; ++i)
            close(grants[i].fd);
        child_exec(private[1], argv + 5);
    }
    close(private[1]);
    struct grant received;
    receive_grants(private[0], 'L', &received, 1);
    close(private[0]);
    struct pollfd live = {.fd = watch.fd, .events = POLLIN | POLLRDHUP};
    if (poll(&live, 1, 0) != 0 || send(control, "A", 1, MSG_NOSIGNAL) != 1)
        fail("confirm active Wolf controller watch");
    close(control);
    int child_pidfd = syscall(SYS_pidfd_open, child, 0);
    if (child_pidfd < 0)
        fail("target pidfd");
    int reap_fd = signalfd(-1, &child_signal, SFD_CLOEXEC | SFD_NONBLOCK);
    if (reap_fd < 0)
        fail("relay signalfd");
    struct pollfd fds[] = {{.fd = child_pidfd, .events = POLLIN},
                           {.fd = received.fd, .events = POLLIN},
                           {.fd = reap_fd, .events = POLLIN},
                           {.fd = watch.fd, .events = POLLIN | POLLRDHUP}};
    for (;;) {
        if (poll(fds, sizeof(fds) / sizeof(*fds), -1) < 0) {
            if (errno == EINTR)
                continue;
            fail("relay poll");
        }
        if (fds[3].revents) {
            fputs("Wolf controller lease ended; retiring the controller cohort\n", stderr);
            return 0;
        }
        if (fds[0].revents) {
            int status;
            if (waitpid(child, &status, 0) < 0)
                fail("reap target");
            return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        if (fds[2].revents) {
            struct signalfd_siginfo signal_info;
            if (read(reap_fd, &signal_info, sizeof(signal_info)) < 0 && errno != EAGAIN)
                fail("read relay SIGCHLD");
            int status;
            for (pid_t exited; (exited = waitpid(-1, &status, WNOHANG)) > 0;) {
                if (exited == child)
                    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
            }
        }
        if (fds[1].revents & POLLIN) {
            struct seccomp_notif request = {0};
            if (!ioctl(received.fd, SECCOMP_IOCTL_NOTIF_RECV, &request))
                serve_open(received.fd, &request, argv[4], grants, count);
            else if (errno != EINTR && errno != ENOENT)
                fail("seccomp notification");
        } else if (fds[1].revents) {
            return 1;
        }
    }
}
