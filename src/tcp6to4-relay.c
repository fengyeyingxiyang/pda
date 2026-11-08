/*
 * Minimal IPv6-to-IPv4 TCP relay for Padavan MT7620.
 * Listens on [::]:16899 and forwards each connection to 192.168.123.99:16899.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

#define LISTEN_PORT 16899
#define BACKEND_IP "192.168.123.99"
#define BACKEND_PORT 16899
#define BACKLOG 32
#define BUFSIZE 8192

static int send_all(int fd, const unsigned char *buf, size_t len)
{
    while (len) {
        ssize_t n = send(fd, buf, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/* Copy one direction; EOF half-closes the destination write side. */
static void pump(int from, int to)
{
    unsigned char buf[BUFSIZE];
    for (;;) {
        ssize_t n = recv(from, buf, sizeof(buf), 0);
        if (n == 0) {
            shutdown(to, SHUT_WR);
            return;
        }
        if (n < 0) {
            if (errno == EINTR) continue;
            shutdown(to, SHUT_WR);
            return;
        }
        if (send_all(to, buf, (size_t)n) < 0) {
            shutdown(to, SHUT_WR);
            return;
        }
    }
}

static int connect_backend(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    if (fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(BACKEND_PORT);
    if (inet_pton(AF_INET, BACKEND_IP, &addr.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void handle_client(int listener, int client)
{
    int backend;
    pid_t worker;
    close(listener);
    signal(SIGCHLD, SIG_DFL);
    backend = connect_backend();
    if (backend < 0) {
        syslog(LOG_WARNING, "backend connect failed: %s", strerror(errno));
        close(client);
        _exit(1);
    }

    worker = fork();
    if (worker == 0) {
        pump(client, backend);
        close(client);
        close(backend);
        _exit(0);
    }
    if (worker < 0) {
        pump(client, backend);
        pump(backend, client);
    } else {
        pump(backend, client);
        (void)waitpid(worker, NULL, 0);
    }
    close(client);
    close(backend);
    _exit(0);
}

int main(void)
{
    int listener, one = 1;
    struct sockaddr_in6 addr;

    openlog("tcp6to4-relay", LOG_PID, LOG_DAEMON);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);

    listener = socket(AF_INET6, SOCK_STREAM, 0);
    if (listener < 0) {
        syslog(LOG_ERR, "IPv6 socket failed: %s", strerror(errno));
        return 1;
    }
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(listener, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));

    memset(&addr, 0, sizeof(addr));
    addr.sin6_family = AF_INET6;
    addr.sin6_addr = in6addr_any;
    addr.sin6_port = htons(LISTEN_PORT);

    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(listener, BACKLOG) < 0) {
        syslog(LOG_ERR, "listen on TCP6 port %d failed: %s",
               LISTEN_PORT, strerror(errno));
        close(listener);
        return 1;
    }
    syslog(LOG_NOTICE, "listening on [::]:%d -> %s:%d",
           LISTEN_PORT, BACKEND_IP, BACKEND_PORT);

    for (;;) {
        int client = accept(listener, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) continue;
            syslog(LOG_WARNING, "accept failed: %s", strerror(errno));
            sleep(1);
            continue;
        }
        if (fork() == 0)
            handle_client(listener, client);
        close(client);
    }
}
