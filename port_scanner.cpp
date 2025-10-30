#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

struct ScanResult {
    int port;
    bool open;
    std::string banner;
};

std::atomic<int> next_port_idx;
std::mutex results_mutex;
std::vector<ScanResult> results;

std::vector<int> make_port_list(int start_port, int end_port) {
    std::vector<int> p;
    for (int i = start_port; i <= end_port; ++i) p.push_back(i);
    return p;
}

bool set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1) return false;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) return false;
    return true;
}

// Try to read a small banner (non-blocking) up to max_bytes, returns string (may be empty)
std::string try_read_banner(int sock, int max_bytes = 128, int timeout_ms = 200) {
    std::string banner;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(sock, &rfds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int rv = select(sock + 1, &rfds, nullptr, nullptr, &tv);
    if (rv > 0 && FD_ISSET(sock, &rfds)) {
        char buf[129];
        ssize_t n = recv(sock, buf, max_bytes, 0);
        if (n > 0) {
            banner.assign(buf, buf + n);
        }
    }
    return banner;
}

// Attempt a non-blocking connect with timeout_ms milliseconds
bool connect_with_timeout(int sock, const struct sockaddr *addr, socklen_t addrlen, int timeout_ms) {
    if (!set_nonblocking(sock)) return false;

    int res = connect(sock, addr, addrlen);
    if (res == 0) {
        // connected immediately
        return true;
    }

    if (errno != EINPROGRESS) {
        return false;
    }

    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(sock, &wfds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int sel = select(sock + 1, nullptr, &wfds, nullptr, &tv);
    if (sel > 0 && FD_ISSET(sock, &wfds)) {
        int err = 0;
        socklen_t len = sizeof(err);
        if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &len) < 0) return false;
        if (err == 0) return true;
        return false;
    }
    // timeout or error
    return false;
}

void worker_thread(const std::string &ip_str, const std::string &port_proto, const std::vector<int> &ports, int timeout_ms) {
    int idx;
    while ((idx = next_port_idx.fetch_add(1)) < (int)ports.size()) {
        int port = ports[idx];

        // Create socket (IPv4 only here)
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) continue;

        struct sockaddr_in server_addr;
        memset(&server_addr, 0, sizeof(server_addr));
        server_addr.sin_family = AF_INET;
        server_addr.sin_port = htons(port);
        inet_pton(AF_INET, ip_str.c_str(), &server_addr.sin_addr);

        bool open = connect_with_timeout(sock, (struct sockaddr *)&server_addr, sizeof(server_addr), timeout_ms);

        std::string banner;
        if (open) {
            // Optionally try to read a small banner (e.g., FTP/HTTP servers sometimes send)
            banner = try_read_banner(sock, 256, 150);
        }

        {
            std::lock_guard<std::mutex> lock(results_mutex);
            results.push_back({port, open, banner});
        }

        close(sock);
    }
}

bool resolve_hostname(const std::string &host, std::string &out_ip) {
    struct addrinfo hints, *res = nullptr;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET; // IPv4
    hints.ai_socktype = SOCK_STREAM;
    int rv = getaddrinfo(host.c_str(), nullptr, &hints, &res);
    if (rv != 0) {
        return false;
    }
    char ipbuf[INET_ADDRSTRLEN];
    struct sockaddr_in *addr = (struct sockaddr_in *)res->ai_addr;
    inet_ntop(AF_INET, &(addr->sin_addr), ipbuf, sizeof(ipbuf));
    out_ip = ipbuf;
    freeaddrinfo(res);
    return true;
}

int main(int argc, char *argv[]) {
    if (argc < 4) {
        std::cout << "Usage: " << argv[0] << " <host> <start_port> <end_port> [threads] [timeout_ms]\n";
        std::cout << "Example: " << argv[0] << " example.com 1 1024 50 300\n";
        return 1;
    }

    std::string host = argv[1];
    int start_port = std::stoi(argv[2]);
    int end_port = std::stoi(argv[3]);
    int threads = (argc >= 5) ? std::stoi(argv[4]) : 32;
    int timeout_ms = (argc >= 6) ? std::stoi(argv[5]) : 300; // connect timeout ms

    if (start_port < 1) start_port = 1;
    if (end_port > 65535) end_port = 65535;
    if (start_port > end_port) std::swap(start_port, end_port);

    std::string ip;
    if (!resolve_hostname(host, ip)) {
        std::cerr << "Failed to resolve host: " << host << "\n";
        return 2;
    }
    std::cout << "Scanning host " << host << " (" << ip << ") ports " << start_port << "-" << end_port << "\n";
    std::vector<int> ports = make_port_list(start_port, end_port);

    next_port_idx = 0;
    results.clear();

    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i) {
        pool.emplace_back(worker_thread, ip, std::string("tcp"), std::cref(ports), timeout_ms);
    }

    for (auto &t : pool) t.join();

    // Sort results by port (simple bubble/insert using std::sort would be nicer)
    std::sort(results.begin(), results.end(), [](const ScanResult &a, const ScanResult &b) {
        return a.port < b.port;
    });

    // Print and save results
    std::ofstream fout("results.txt");
    for (const auto &r : results) {
        std::string line = std::to_string(r.port) + (r.open ? " OPEN" : " CLOSED");
        std::cout << line;
        if (!r.banner.empty()) {
            std::cout << " — banner: " << r.banner;
            line += " — banner: " + r.banner;
        }
        std::cout << "\n";
        fout << line << "\n";
    }
    fout.close();

    std::cout << "Scan complete. Results saved to results.txt\n";
    return 0;
}
