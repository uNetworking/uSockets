/* Runs out of descriptors with two connections in the backlog. The loop must not spin and must not exit.
 * The first one is accepted on the next sweep, the second one as soon as the first one closes. */
#include <libusockets.h>
#include <stdio.h>

/* Windows has no setrlimit, and macOS drops the connection when accept fails, so it does not spin */
#if defined(_WIN32) || defined(__APPLE__)
int main() {
    printf("SKIPPED\n");
    return 0;
}
#else

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define PORT 3001
#define MAX_ITERATIONS 100

struct us_listen_socket_t *listen_socket;
struct us_timer_t *timer;
struct us_socket_t *first_socket;
int spare_fd = -1, accepted;
time_t first_closed;

/* Does not run the leak check, it has no descriptors to work with */
void fail(const char *reason) {
    printf("FAILED: %s\n", reason);
    fflush(stdout);
    _exit(1);
}

void on_noop(struct us_loop_t *loop) {}

void on_close_first(struct us_timer_t *t) {
    first_closed = time(0);
    us_socket_close(0, first_socket, 0, 0);
}

/* After one second without descriptors, free a single one */
void on_free_one(struct us_timer_t *t) {
    long long iterations = us_loop_iteration_number(us_timer_loop(t));
    printf("Loop iterations while out of descriptors: %lld\n", iterations);
    if (accepted) {
        fail("accepted without descriptors");
    }
    if (iterations > MAX_ITERATIONS) {
        fail("the loop spins");
    }
    close(spare_fd);
}

struct us_socket_t *on_open(struct us_socket_t *s, int is_client, char *ip, int ip_length) {
    if (++accepted == 1) {
        first_socket = s;
        us_timer_set(timer, on_close_first, 200, 0);
        return s;
    }

    /* The sweep runs every 4 seconds */
    if (!first_closed || time(0) - first_closed > 2) {
        fail("a closed socket did not resume the listen socket");
    }
    us_listen_socket_close(0, listen_socket);
    return us_socket_close(0, s, 0, 0);
}

struct us_socket_t *on_data(struct us_socket_t *s, char *data, int length) {
    return s;
}

struct us_socket_t *on_close(struct us_socket_t *s, int code, void *reason) {
    return s;
}

struct us_socket_t *on_end(struct us_socket_t *s) {
    return us_socket_close(0, s, 0, 0);
}

void connect_client() {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1 || connect(fd, (struct sockaddr *) &addr, sizeof(addr))) {
        fail("cannot connect");
    }
}

int main() {
    struct us_loop_t *loop = us_create_loop(0, on_noop, on_noop, on_noop, 0);

    struct us_socket_context_options_t options = {0};
    struct us_socket_context_t *context = us_create_socket_context(0, loop, 0, options);
    us_socket_context_on_open(0, context, on_open);
    us_socket_context_on_data(0, context, on_data);
    us_socket_context_on_close(0, context, on_close);
    us_socket_context_on_end(0, context, on_end);

    listen_socket = us_socket_context_listen(0, context, "127.0.0.1", PORT, 0, 0);
    if (!listen_socket) {
        fail("cannot listen");
    }

    timer = us_create_timer(loop, 1, 0);
    us_timer_set(timer, on_free_one, 1000, 0);

    /* Both wait in the backlog until the loop runs */
    connect_client();
    connect_client();

    struct rlimit limit;
    getrlimit(RLIMIT_NOFILE, &limit);
    rlim_t old_limit = limit.rlim_cur;
    limit.rlim_cur = 64;
    setrlimit(RLIMIT_NOFILE, &limit);
    for (int fd; (fd = dup(0)) != -1;) {
        spare_fd = fd;
    }

    /* Ends the test if the loop never falls through */
    alarm(20);
    us_loop_run(loop);

    if (accepted != 2) {
        fail("the loop ended before both connections were accepted");
    }

    limit.rlim_cur = old_limit;
    setrlimit(RLIMIT_NOFILE, &limit);
    us_timer_close(timer);
    us_socket_context_free(0, context);
    us_loop_free(loop);
    printf("ALL GOOD\n");
    return 0;
}
#endif
