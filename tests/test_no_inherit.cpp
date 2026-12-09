// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The service's sockets and pipes stay out of the programs it starts (platform/evo_process.cpp): a program started
// while the phone listener runs no longer keeps its port, the children get SIGPIPE back, and the supervisor's
// start drops what it inherited.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "car_inbox.hpp"
#include "evo_process.hpp"
#include "kombi_client.hpp"
#include "kombi_fake_kombi.hpp"
#include "tcp_server.hpp"

#define CHECK(x)                                                \
    do {                                                        \
        if (!(x)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
            exit(1);                                            \
        }                                                       \
    } while (0)

namespace {

std::atomic<int> g_phone(-1);

void onPhone(int fd, void*) {
    g_phone = fd;
}

// The descriptors a program started by the service holds, as its own /proc lists them.
std::set<int> childDescriptors() {
    std::string out;
    CHECK(evo::runCommand("/bin/sh", std::vector<std::string>{"-c", "ls /proc/$$/fd"}, out));
    std::set<int> fds;
    std::istringstream words(out);
    int fd;
    while (words >> fd) {
        fds.insert(fd);
    }
    return fds;
}

bool closeOnExec(int fd) {
    const int flags = fcntl(fd, F_GETFD);
    return flags >= 0 && (flags & FD_CLOEXEC);
}

uint16_t freePort() {
    const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in a = sockaddr_in();
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(a);
    CHECK(s >= 0 && bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 &&
          getsockname(s, reinterpret_cast<sockaddr*>(&a), &size) == 0);
    close(s);
    return ntohs(a.sin_port);
}

// A phone connecting; its own socket is close-on-exec, so that only the service's are counted.
int dial(uint16_t port) {
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in to = sockaddr_in();
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0);
    return fd;
}

bool waitForPhone() {
    for (int i = 0; i < 300 && g_phone < 0; ++i) {
        usleep(10000);
    }
    return g_phone >= 0;
}

void* runSleep(void*) {
    std::string out;
    evo::runCommand("/bin/sleep", std::vector<std::string>(1, "2"), out, 5000);
    return nullptr;
}

}  // namespace

int main() {
    signal(SIGPIPE, SIG_IGN);  // as the service does (core/crash_handler.cpp)
    const std::set<int> before = childDescriptors();
    CHECK(before.count(0) && before.count(1));

    // The listener, a phone it accepted, the session's inbox and the cluster link: none reaches a child.
    const uint16_t port = freePort();
    aa::TcpServer server(port);
    server.setConnectionCallback(onPhone);
    CHECK(server.start());
    const int phone = dial(port);
    CHECK(waitForPhone() && closeOnExec(g_phone));
    {
        aa::CarInbox inbox;
        kombitest::FakeKombi kombi;
        evo::kombi::ClusterLink link("127.0.0.1", kombi.port());
        evo::kombi::RouteGraph graph;
        std::vector<evo::kombi::Request> requests;
        CHECK(graph.routeStart(
            evo::kombi::ClusterManeuver(evo::kombi::kLeft, "TEST ST", "0.5", evo::kombi::kClusterMiles), requests));
        requests.resize(1);
        CHECK(link.send(requests) == evo::kombi::kSent);  // its connection stays open, shared by the next sends
        CHECK(childDescriptors() == before);
    }
    close(g_phone);
    close(phone);
    g_phone = -1;

    // A program the service started holds no copy of the listener: the listener made again binds, and the next phone
    // is accepted. Before close-on-exec: "bind failed: Address already in use" until the program ended.
    pthread_t child;
    CHECK(pthread_create(&child, nullptr, runSleep, nullptr) == 0);
    usleep(300000);
    server.stop();
    CHECK(server.start());
    const int again = dial(port);
    CHECK(waitForPhone());
    close(g_phone);
    close(again);
    server.stop();
    pthread_join(child, nullptr);

    // The children get SIGPIPE back, which the service ignores: bit 13 of SigIgn is clear in theirs.
    std::string status;
    CHECK(evo::runCommand("/bin/sh", std::vector<std::string>{"-c", "grep SigIgn /proc/$$/status"}, status));
    unsigned long long ignored = ~0ULL;
    CHECK(sscanf(status.c_str(), "SigIgn: %llx", &ignored) == 1);
    CHECK(!(ignored & (1ULL << (SIGPIPE - 1))));

    // The supervisor's start: everything from 3 up closed, 0 to 2 kept.
    int inherited[2];
    CHECK(pipe(inherited) == 0 && inherited[0] > 2 && inherited[1] > 2);
    const pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        evo::closeInheritedDescriptors();
        const bool closed = fcntl(inherited[0], F_GETFD) < 0 && fcntl(inherited[1], F_GETFD) < 0;
        _exit(closed && fcntl(STDOUT_FILENO, F_GETFD) >= 0 ? 0 : 1);
    }
    int code = -1;
    CHECK(waitpid(pid, &code, 0) == pid && WIFEXITED(code) && WEXITSTATUS(code) == 0);
    close(inherited[0]);
    close(inherited[1]);

    puts(
        "PASS no inherit: listener, accepted phone, session inbox and cluster link kept from child programs, the "
        "listener made again while a child runs, SIGPIPE back to default in children, the supervisor's inherited "
        "descriptors closed");
    return 0;
}
