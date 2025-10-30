# C++ Multithreaded Port Scanner

A simple multithreaded TCP port scanner written in C++ (POSIX).  
Scans a range of ports concurrently using non-blocking connect + select.

## Build

```bash
g++ -std=c++17 -pthread port_scanner.cpp -o port_scanner
```

Usage

```bash
./port_scanner <host> <start_port> <end_port> [threads] [timeout_ms]
# Example:
./port_scanner example.com 1 1024 50 300

```

Output

Prints results to stdout and saves to results.txt.
