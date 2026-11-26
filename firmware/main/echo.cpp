/*
 * TCP test services for the protocol tests (CONFIG_C5_ECHO_SERVICE), on the stick itself:
 * echo (port 7) returns what a client sends, discard (port 9) drops it, source (port 19)
 * sends zeros without end. They measure each direction of the USB link without the
 * radio. One task serves up to link::kMaxConns clients; a client that closes its side is
 * closed too.
 */
#include "echo.hpp"

#include "sdkconfig.h"

#if CONFIG_C5_ECHO_SERVICE

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link_session.hpp"
#include "lwip/sockets.h"

namespace c5::echo {

namespace {

const char *TAG = "test";

enum class Service : uint8_t { Echo, Discard, Source };

struct Listener {
    Service service;
    uint16_t port;
    int fd;
};

struct Client {
    int fd = -1;
    Service service = Service::Echo;
};

Listener s_listeners[] = {{Service::Echo, 7, -1}, {Service::Discard, 9, -1},
                          {Service::Source, 19, -1}};
Client s_clients[link::kMaxConns];
uint8_t s_buf[1400];

bool listen_on(Listener &l)
{
    l.fd = socket(AF_INET6, SOCK_STREAM, 0);
    sockaddr_in6 sa = {};
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons(l.port);
    return l.fd >= 0 && bind(l.fd, reinterpret_cast<sockaddr *>(&sa), sizeof(sa)) == 0 &&
           listen(l.fd, link::kMaxConns) == 0;
}

void drop(Client &c)
{
    close(c.fd);
    c = Client{};
}

// Serve one client whose socket is ready.
void serve(Client &c, bool readable, bool writable)
{
    if (c.service == Service::Source) {
        if (readable && recv(c.fd, s_buf, sizeof(s_buf), MSG_DONTWAIT) == 0) {
            drop(c);                        // the client closed its side
        } else if (writable) {
            std::memset(s_buf, 0, sizeof(s_buf));
            if (send(c.fd, s_buf, sizeof(s_buf), MSG_DONTWAIT) < 0 && errno != EAGAIN) {
                drop(c);
            }
        }
        return;
    }
    if (!readable) {
        return;
    }
    const int n = recv(c.fd, s_buf, sizeof(s_buf), 0);
    if (n <= 0) {
        drop(c);
        return;
    }
    if (c.service == Service::Echo) {
        int sent = 0;
        while (sent < n) {
            const int w = send(c.fd, s_buf + sent, n - sent, 0);
            if (w <= 0) {
                drop(c);
                return;
            }
            sent += w;
        }
    }
}

void task(void *)
{
    for (Listener &l : s_listeners) {
        if (!listen_on(l)) {
            ESP_LOGE(TAG, "cannot listen on port %u", l.port);
            vTaskDelete(nullptr);
            return;
        }
    }
    ESP_LOGW(TAG, "test build: echo 7, discard 9, source 19");
    while (true) {
        fd_set rf, wf;
        FD_ZERO(&rf);
        FD_ZERO(&wf);
        int maxfd = -1;
        for (const Listener &l : s_listeners) {
            FD_SET(l.fd, &rf);
            maxfd = l.fd > maxfd ? l.fd : maxfd;
        }
        for (const Client &c : s_clients) {
            if (c.fd >= 0) {
                FD_SET(c.fd, &rf);
                if (c.service == Service::Source) {
                    FD_SET(c.fd, &wf);
                }
                maxfd = c.fd > maxfd ? c.fd : maxfd;
            }
        }
        if (select(maxfd + 1, &rf, &wf, nullptr, nullptr) <= 0) {
            continue;
        }
        for (const Listener &l : s_listeners) {
            if (!FD_ISSET(l.fd, &rf)) {
                continue;
            }
            const int fd = accept(l.fd, nullptr, nullptr);
            Client *slot = nullptr;
            for (Client &c : s_clients) {
                if (c.fd < 0) {
                    slot = &c;
                    break;
                }
            }
            if (fd >= 0 && slot) {
                slot->fd = fd;
                slot->service = l.service;
            } else if (fd >= 0) {
                close(fd);
            }
        }
        for (Client &c : s_clients) {
            if (c.fd >= 0) {
                serve(c, FD_ISSET(c.fd, &rf), FD_ISSET(c.fd, &wf));
            }
        }
    }
}

}  // namespace

// Above the connection task (5): the services drain their sockets at once, like a peer
// that reads quickly. Below it, their receive windows filled up and lwIP's tcpip task spun
// on empty ACKs over the loopback until the task watchdog fired.
void start()
{
    xTaskCreate(task, "test", 4096, nullptr, 6, nullptr);
}

}  // namespace c5::echo

#else

namespace c5::echo {

void start() {}

}  // namespace c5::echo

#endif
