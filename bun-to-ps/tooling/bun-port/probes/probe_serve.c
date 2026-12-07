/* PS5Term - probe_serve: the socket and kqueue behaviour uSockets' Bun.serve relies on.
 * A: SOCK_NONBLOCK|SOCK_CLOEXEC listener, empty accept is EAGAIN.
 * B: EVFILT_USER add + NOTE_TRIGGER from another thread (uSockets' async wakeup).
 * C: change batch [READ EV_DELETE (absent), READ EV_ADD] with nevents=0 (diagnostic only).
 * D: SO_ACCEPTFILTER "dataready" does not hold connections.
 * E: loopback connect/accept4/ping/pong on the A listener.
 * Every wait is bounded. GPL-3.0-or-later. */
#include <sys/types.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <time.h>

#include "probe.h"

#define NAME "probe_serve"
#define CHECK_OK(x) PROBE_LOG(NAME, "check %s: ok", x)
#define CHECK_FAIL(x, ...)                                                                          \
    do                                                                                             \
    {                                                                                              \
        char detail_[256];                                                                         \
        snprintf(detail_, sizeof detail_, __VA_ARGS__);                                            \
        PROBE_LOG(NAME, "check %s: FAIL %s", x, detail_);                                          \
    } while (0)

static int listener(struct sockaddr_in *bound, int with_flags)
{
    int type = SOCK_STREAM | (with_flags ? SOCK_NONBLOCK | SOCK_CLOEXEC : 0);
    int fd = socket(AF_INET, type, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in addr = {.sin_len = sizeof addr, .sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t length = sizeof *bound;
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) || listen(fd, 512) ||
        getsockname(fd, (struct sockaddr *)bound, &length))
    {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

static int client(const struct sockaddr_in *to)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK))
    {
        close(fd);
        return -1;
    }
    if (connect(fd, (const struct sockaddr *)to, sizeof *to) && errno != EINPROGRESS)
    {
        close(fd);
        return -1;
    }
    return fd;
}

/* Waits up to ms for fd to be readable through a fresh kqueue; 1 readable, 0 timeout, -1 error. */
static int kq_readable(int fd, int ms)
{
    int kq = kqueue();
    if (kq < 0)
        return -1;
    struct kevent change, event;
    EV_SET(&change, fd, EVFILT_READ, EV_ADD, 0, 0, NULL);
    struct timespec timeout = {ms / 1000, (ms % 1000) * 1000000L};
    int got = kevent(kq, &change, 1, &event, 1, &timeout);
    close(kq);
    if (got < 0)
        return -1;
    return got == 1 && event.filter == EVFILT_READ && !(event.flags & EV_ERROR);
}

static int writable_within(int fd, int ms)
{
    struct pollfd p = {fd, POLLOUT, 0};
    return poll(&p, 1, ms) == 1 && (p.revents & POLLOUT);
}

static int check_a(int *out_fd, struct sockaddr_in *bound)
{
    int fd = listener(bound, 1);
    if (fd < 0)
    {
        CHECK_FAIL("A", "socket/bind/listen errno=%d", errno);
        return 1;
    }
    int failed = 0;
    int fl = fcntl(fd, F_GETFL), fd_flags = fcntl(fd, F_GETFD);
    PROBE_LOG(NAME, "check A: F_GETFL=%#x (O_NONBLOCK %s) F_GETFD=%#x (FD_CLOEXEC %s)", fl,
              fl >= 0 && (fl & O_NONBLOCK) ? "set" : "missing", fd_flags,
              fd_flags >= 0 && (fd_flags & FD_CLOEXEC) ? "set" : "missing");
    if (fl < 0 || !(fl & O_NONBLOCK) || fd_flags < 0 || !(fd_flags & FD_CLOEXEC))
    {
        CHECK_FAIL("A", "flag not set F_GETFL=%#x F_GETFD=%#x", fl, fd_flags);
        failed = 1;
        /* Set them by hand so the accept check below can never block and E still runs. */
        if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) || fcntl(fd, F_SETFD, FD_CLOEXEC))
        {
            CHECK_FAIL("A", "fcntl fallback errno=%d", errno);
            close(fd);
            return 1;
        }
    }
    int got = accept(fd, NULL, NULL);
    if (got >= 0 || errno != EAGAIN)
    {
        CHECK_FAIL("A", "empty accept returned %d errno=%d (want EAGAIN)", got, got < 0 ? errno : 0);
        if (got >= 0)
            close(got);
        failed = 1;
    }
    else
        PROBE_LOG(NAME, "check A: empty accept is EAGAIN");
    if (!failed)
        CHECK_OK("A");
    *out_fd = fd;
    return failed;
}

static int marker;

static void *trigger(void *argument)
{
    int kq = *(int *)argument;
    struct timespec pause = {0, 20000000};
    nanosleep(&pause, NULL);
    struct kevent change;
    EV_SET(&change, 1, EVFILT_USER, 0, NOTE_TRIGGER, 0, &marker);
    return kevent(kq, &change, 1, NULL, 0, NULL) == 0 ? NULL : (void *)(intptr_t)errno;
}

static int check_b(void)
{
    int kq = kqueue();
    if (kq < 0)
    {
        CHECK_FAIL("B", "kqueue errno=%d", errno);
        return 1;
    }
    struct kevent change, event;
    EV_SET(&change, 1, EVFILT_USER, EV_ADD | EV_ENABLE | EV_CLEAR, 0, 0, &marker);
    if (kevent(kq, &change, 1, NULL, 0, NULL))
    {
        CHECK_FAIL("B", "EV_ADD EVFILT_USER errno=%d", errno);
        close(kq);
        return 1;
    }
    pthread_t thread;
    int error = pthread_create(&thread, NULL, trigger, &kq);
    if (error)
    {
        CHECK_FAIL("B", "pthread_create %d", error);
        close(kq);
        return 1;
    }
    struct timespec timeout = {2, 0};
    int got = kevent(kq, NULL, 0, &event, 1, &timeout);
    int wait_errno = errno;
    void *thread_result = NULL;
    pthread_join(thread, &thread_result);
    if (thread_result)
    {
        CHECK_FAIL("B", "NOTE_TRIGGER errno=%d", (int)(intptr_t)thread_result);
        close(kq);
        return 1;
    }
    if (got != 1 || event.filter != EVFILT_USER || event.udata != &marker)
    {
        CHECK_FAIL("B", "trigger not delivered got=%d errno=%d filter=%d", got,
                   got < 0 ? wait_errno : 0, got == 1 ? event.filter : 0);
        close(kq);
        return 1;
    }
    timeout.tv_sec = 0;
    got = kevent(kq, NULL, 0, &event, 1, &timeout);
    close(kq);
    if (got != 0)
    {
        CHECK_FAIL("B", "EV_CLEAR not honoured, second wait got=%d", got);
        return 1;
    }
    CHECK_OK("B");
    return 0;
}

static void check_c(void)
{
    struct sockaddr_in bound;
    int lfd = listener(&bound, 1);
    if (lfd < 0)
    {
        PROBE_LOG(NAME, "check C: diag listener errno=%d", errno);
        return;
    }
    int kq = kqueue();
    int cfd = client(&bound);
    if (kq < 0 || cfd < 0)
    {
        PROBE_LOG(NAME, "check C: diag setup errno=%d", errno);
        goto out;
    }
    struct kevent changes[2], event;
    EV_SET(&changes[0], cfd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
    EV_SET(&changes[1], cfd, EVFILT_READ, EV_ADD, 0, 0, NULL);
    int r = kevent(kq, changes, 2, NULL, 0, NULL);
    int batch_errno = r < 0 ? errno : 0;
    int sfd = -1;
    if (kq_readable(lfd, 1000) == 1)
        sfd = accept(lfd, NULL, NULL);
    char byte = 'x';
    int sent = sfd >= 0 && send(sfd, &byte, 1, MSG_NOSIGNAL) == 1;
    struct timespec timeout = {0, 500000000};
    int got = kevent(kq, NULL, 0, &event, 1, &timeout);
    int readable = got == 1 && event.filter == EVFILT_READ && (int)event.ident == cfd;
    PROBE_LOG(NAME, "check C: diag batch ret=%d errno=%d sent=%d readable=%d batch-abort=%s", r,
              batch_errno, sent, readable, readable ? "no" : "yes");
    if (sfd >= 0)
        close(sfd);
out:
    if (cfd >= 0)
        close(cfd);
    if (kq >= 0)
        close(kq);
    close(lfd);
}

static int check_d(void)
{
    struct sockaddr_in bound;
    int lfd = listener(&bound, 1);
    if (lfd < 0)
    {
        CHECK_FAIL("D", "listener errno=%d", errno);
        return 1;
    }
    struct accept_filter_arg filter;
    memset(&filter, 0, sizeof filter);
    strncpy(filter.af_name, "dataready", sizeof filter.af_name - 1);
    int r = setsockopt(lfd, SOL_SOCKET, SO_ACCEPTFILTER, &filter, sizeof filter);
    PROBE_LOG(NAME, "check D: setsockopt SO_ACCEPTFILTER dataready ret=%d errno=%d", r, r ? errno : 0);
    if (r)
    {
        close(lfd);
        CHECK_OK("D"); /* uSockets ignores the failure and accepts without the filter. */
        return 0;
    }
    int cfd = client(&bound);
    char byte = 'x';
    int sent = cfd >= 0 && writable_within(cfd, 1000) && send(cfd, &byte, 1, MSG_NOSIGNAL) == 1;
    int readable = sent ? kq_readable(lfd, 1000) : 0;
    int sfd = readable == 1 ? accept(lfd, NULL, NULL) : -1;
    int failed = sfd < 0;
    if (failed)
        CHECK_FAIL("D", "filter holds connections sent=%d readable=%d errno=%d", sent, readable, errno);
    else
        CHECK_OK("D");
    if (sfd >= 0)
        close(sfd);
    if (cfd >= 0)
        close(cfd);
    close(lfd);
    return failed;
}

static int check_e(int lfd, const struct sockaddr_in *bound)
{
    int cfd = client(bound), sfd = -1, failed = 1;
    char buffer[8];
    if (cfd < 0)
    {
        CHECK_FAIL("E", "client errno=%d", errno);
        return 1;
    }
    if (kq_readable(lfd, 1000) != 1)
    {
        CHECK_FAIL("E", "listener not readable within 1 s errno=%d", errno);
        goto out;
    }
    sfd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (sfd < 0)
    {
        CHECK_FAIL("E", "accept4 errno=%d", errno);
        goto out;
    }
    if (!writable_within(cfd, 1000) || send(cfd, "ping", 4, MSG_NOSIGNAL) != 4)
    {
        CHECK_FAIL("E", "client send errno=%d", errno);
        goto out;
    }
    if (kq_readable(sfd, 1000) != 1 || recv(sfd, buffer, sizeof buffer, 0) != 4 ||
        memcmp(buffer, "ping", 4))
    {
        CHECK_FAIL("E", "server recv errno=%d", errno);
        goto out;
    }
    if (send(sfd, "pong", 4, MSG_NOSIGNAL) != 4)
    {
        CHECK_FAIL("E", "server send errno=%d", errno);
        goto out;
    }
    if (kq_readable(cfd, 1000) != 1 || recv(cfd, buffer, sizeof buffer, 0) != 4 ||
        memcmp(buffer, "pong", 4))
    {
        CHECK_FAIL("E", "client recv errno=%d", errno);
        goto out;
    }
    CHECK_OK("E");
    failed = 0;
out:
    if (sfd >= 0)
        close(sfd);
    close(cfd);
    return failed;
}

/* F: the same batch as C with EV_RECEIPT and a receipt slot per change (the uSockets kevent64
 * shim fix): every change is applied and reported, the failed delete as EV_ERROR/ENOENT. */
static int check_f(void)
{
    struct sockaddr_in bound;
    int lfd = listener(&bound, 1);
    if (lfd < 0)
    {
        CHECK_FAIL("F", "listener errno=%d", errno);
        return 1;
    }
    int kq = kqueue(), cfd = client(&bound), sfd = -1, failed = 1;
    if (kq < 0 || cfd < 0)
    {
        CHECK_FAIL("F", "setup errno=%d", errno);
        goto out;
    }
    struct kevent changes[2], event;
    EV_SET(&changes[0], cfd, EVFILT_READ, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    EV_SET(&changes[1], cfd, EVFILT_READ, EV_ADD | EV_RECEIPT, 0, 0, NULL);
    struct timespec zero = {0, 0};
    int r = kevent(kq, changes, 2, changes, 2, &zero);
    PROBE_LOG(NAME, "check F: receipt ret=%d errno=%d [0] flags=%#x data=%ld [1] flags=%#x data=%ld", r,
              r < 0 ? errno : 0, r > 0 ? changes[0].flags : 0, r > 0 ? (long)changes[0].data : 0,
              r > 1 ? changes[1].flags : 0, r > 1 ? (long)changes[1].data : 0);
    if (r != 2 || !(changes[0].flags & EV_ERROR) || changes[0].data != ENOENT ||
        !(changes[1].flags & EV_ERROR) || changes[1].data != 0)
    {
        CHECK_FAIL("F", "receipts not as expected");
        goto out;
    }
    if (kq_readable(lfd, 1000) == 1)
        sfd = accept(lfd, NULL, NULL);
    char byte = 'x';
    if (sfd < 0 || send(sfd, &byte, 1, MSG_NOSIGNAL) != 1)
    {
        CHECK_FAIL("F", "server side errno=%d", errno);
        goto out;
    }
    struct timespec timeout = {0, 500000000};
    int got = kevent(kq, NULL, 0, &event, 1, &timeout);
    if (got != 1 || event.filter != EVFILT_READ || (int)event.ident != cfd)
    {
        CHECK_FAIL("F", "EV_ADD after the failed delete not applied (got=%d)", got);
        goto out;
    }
    CHECK_OK("F");
    failed = 0;
out:
    if (sfd >= 0)
        close(sfd);
    if (cfd >= 0)
        close(cfd);
    if (kq >= 0)
        close(kq);
    close(lfd);
    return failed;
}

int main(void)
{
    PROBE_START(NAME);
    int failures = 0, lfd = -1;
    struct sockaddr_in bound;
    failures += check_a(&lfd, &bound);
    failures += check_b();
    check_c();
    failures += check_d();
    failures += check_f();
    if (lfd >= 0)
    {
        failures += check_e(lfd, &bound);
        close(lfd);
    }
    else
    {
        CHECK_FAIL("E", "skipped: no A listener");
        failures++;
    }
    if (failures)
        return PROBE_FAIL(NAME, "checks failed", EINVAL);
    return PROBE_PASS(NAME);
}
