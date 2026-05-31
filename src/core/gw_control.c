#include "gw_control.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <pthread.h>
#include <sys/stat.h>

struct gw_control_server {
    int listen_fd;
    bool running;
    pthread_t thread;
    gw_control_handler_t handler;
    void *user_data;
};

gw_control_server_t *gw_control_server_create(void) {
    gw_control_server_t *server = calloc(1, sizeof(gw_control_server_t));
    if (!server) return NULL;

    server->listen_fd = -1;
    server->handler = NULL;
    server->user_data = NULL;
    return server;
}

void gw_control_server_destroy(gw_control_server_t *server) {
    if (!server) return;

    gw_control_server_stop(server);
    free(server);
}

static void *control_thread_func(void *arg) {
    gw_control_server_t *server = (gw_control_server_t *)arg;

    EG_LOG_INFO("Control server started on %s", GW_CONTROL_SOCKET);

    while (server->running) {
        struct sockaddr_un client_addr;
        socklen_t client_len = sizeof(client_addr);

        int client_fd = accept(server->listen_fd,
            (struct sockaddr *)&client_addr, &client_len);

        if (client_fd < 0) {
            if (server->running) {
                usleep(100000);
            }
            continue;
        }

        gw_control_request_t req;
        ssize_t n = recv(client_fd, &req, sizeof(req), 0);

        if (n == sizeof(req)) {
            gw_control_response_t resp;
            memset(&resp, 0, sizeof(resp));
            resp.status = -1;
            snprintf(resp.message, sizeof(resp.message), "Unknown command");

            if (server->handler) {
                server->handler(req.cmd, req.rule_id, &resp, server->user_data);
            }

            send(client_fd, &resp, sizeof(resp), 0);
        }

        close(client_fd);
    }

    EG_LOG_INFO("Control server stopped");
    return NULL;
}

int gw_control_server_start(gw_control_server_t *server, void *gateway_ctx) {
    if (!server) return EG_INVALID;

    unlink(GW_CONTROL_SOCKET);

    server->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server->listen_fd < 0) {
        EG_LOG_ERROR("Failed to create control socket");
        return EG_ERROR;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, GW_CONTROL_SOCKET, sizeof(addr.sun_path) - 1);

    if (bind(server->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        EG_LOG_ERROR("Failed to bind control socket: %s", strerror(errno));
        close(server->listen_fd);
        server->listen_fd = -1;
        return EG_ERROR;
    }

    chmod(GW_CONTROL_SOCKET, 0666);

    if (listen(server->listen_fd, 5) < 0) {
        EG_LOG_ERROR("Failed to listen on control socket");
        close(server->listen_fd);
        unlink(GW_CONTROL_SOCKET);
        server->listen_fd = -1;
        return EG_ERROR;
    }

    server->running = true;
    server->user_data = gateway_ctx;

    if (pthread_create(&server->thread, NULL, control_thread_func, server) != 0) {
        EG_LOG_ERROR("Failed to create control thread");
        close(server->listen_fd);
        unlink(GW_CONTROL_SOCKET);
        server->listen_fd = -1;
        server->running = false;
        return EG_ERROR;
    }

    return EG_OK;
}

void gw_control_server_stop(gw_control_server_t *server) {
    if (!server) return;

    server->running = false;

    if (server->listen_fd >= 0) {
        shutdown(server->listen_fd, SHUT_RDWR);
        close(server->listen_fd);
        server->listen_fd = -1;
    }

    if (server->thread) {
        pthread_join(server->thread, NULL);
        server->thread = 0;
    }

    unlink(GW_CONTROL_SOCKET);
}

void gw_control_set_handler(gw_control_server_t *server,
    gw_control_handler_t handler, void *user_data) {

    if (!server) return;
    server->handler = handler;
    server->user_data = user_data;
}

int gw_control_send_command(gw_control_request_t *req, gw_control_response_t *resp) {
    if (!req || !resp) return EG_INVALID;

    int sock_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sock_fd < 0) {
        return EG_ERROR;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, GW_CONTROL_SOCKET, sizeof(addr.sun_path) - 1);

    if (connect(sock_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(sock_fd);
        return EG_ERROR;
    }

    if (send(sock_fd, req, sizeof(*req), 0) != sizeof(*req)) {
        close(sock_fd);
        return EG_ERROR;
    }

    ssize_t n = recv(sock_fd, resp, sizeof(*resp), 0);
    close(sock_fd);

    if (n != sizeof(*resp)) {
        return EG_ERROR;
    }

    return EG_OK;
}
