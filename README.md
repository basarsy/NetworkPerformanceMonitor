# Network Performance Monitor

C++ implementation of a Network Performance Monitor with client-server architecture for monitoring bandwidth, latency, jitter, packet loss, and file transfer.

## Demo

A server simulating a noisy 8 dB channel (left) and a client that pings it, sends an image and asks for statistics (right):

![Terminal recording: the client pings the server, sends test.png and requests statistics](docs/demo.gif)

The server flips bits in received files according to the simulated signal-to-noise ratio. Below is the same picture, sent as raw RGB pixels and received at three SNR levels:

![The same picture received at 20 dB without errors, at 8 dB with a few wrong pixels and at 5 dB with visible noise](docs/channel-noise.png)

| `--snr` | Theoretical BER | Measured BER | Bits flipped (of 1,622,400) |
|---------|-----------------|--------------|-----------------------------|
| 20 | 1.86e-44 | 0 | 0 |
| 8 | 9.09e-04 | 9.36e-04 | 1,519 |
| 5 | 2.12e-02 | 2.11e-02 | 34,295 |

### Try it yourself

```bash
cd network_monitor
./compile.sh
./netserver --snr 8
```

In a second terminal:

```bash
cd network_monitor
./netmonitor --connect localhost --server-ping --count 5
./netmonitor --connect localhost --send test.png
./netmonitor --connect localhost --server-stats
cmp -l test.png received_files/test.png | wc -l   # number of corrupted bytes
```

At 8 dB the received PNG usually no longer opens, because compressed formats do not survive bit errors. Start the server with `--no-bit-errors` to receive exact copies.

## Overview

The monitor collects real-time network telemetry directly from Linux system interfaces (no third‑party dependencies). It consists of two components:

### Client (`netmonitor`)
- **Bandwidth analytics** from `/proc/net/dev`, with single-shot or continuous sampling
- **ICMP latency and jitter** measurement using raw-socket echo requests
- **Packet loss statistics**, including min/max/avg RTT and jitter calculations
- **Connection insights** by parsing `/proc/net/tcp` and `/proc/net/udp`
- **Server communication** via TCP for ping and file transfer
- **CSV logging** for all metrics

### Server (`netserver`)
- **TCP server** that accepts client connections
- **File receiving** with transfer statistics
- **Ping response** for latency measurement
- **Real-time logging** of all network activity
- **Session statistics** display
- **Channel simulation** with SNR, BER, and Shannon capacity calculations

## Build Instructions

```bash
cd network_monitor
./compile.sh
```

This will create:
- `netmonitor` - Client executable
- `netserver` - Server executable

## Usage Examples

### Server Mode

**Start the server (default port 8888):**
```bash
./netserver
```

**Start server on custom port:**
```bash
./netserver --port 9000
```

### Client-Server Communication

**Connect to server and ping:**
```bash
./netmonitor --connect localhost --server-ping --count 5
```

**Connect to server and send a file:**
```bash
./netmonitor --connect localhost --send image.png --log transfer.csv
```

**Connect to remote server:**
```bash
./netmonitor --connect 192.168.1.100 --port 9000 --send document.pdf
```

**Get server statistics:**
```bash
./netmonitor --connect localhost --server-stats
```

### Local Monitoring

**List available network interfaces:**
```bash
./netmonitor --list
```

**Single bandwidth measurement:**
```bash
./netmonitor --interface eth0 --log bandwidth.csv
```

**Continuous monitoring (Ctrl+C to stop):**
```bash
./netmonitor --monitor wlan0 --interval 2 --log continuous.csv
```

### ICMP Latency (Requires Root)

**Single ping:**
```bash
sudo ./netmonitor --ping 8.8.8.8
```

**Ping with custom timeout:**
```bash
sudo ./netmonitor --ping google.com --timeout 2000 --log latency.csv
```

### Packet Loss Detection (Requires Root)

**Packet loss test:**
```bash
sudo ./netmonitor --packetloss 8.8.8.8 --count 20 --log packetloss.csv
```

### Connection Statistics

**Display active connections:**
```bash
./netmonitor --connections --log connections.csv
```

## Protocol

The client and server communicate using a custom binary protocol:

| Field | Size | Description |
|-------|------|-------------|
| Magic | 4 bytes | `0x4E504D31` ("NPM1") |
| Version | 1 byte | Protocol version |
| Message Type | 1 byte | Command type |
| Payload Size | 4 bytes | Size of following data |
| Sequence | 4 bytes | Packet sequence number |
| Timestamp | 8 bytes | Milliseconds since epoch |

**Message Types:**
- `0x01` - Ping Request
- `0x02` - Ping Response  
- `0x10` - File Transfer Start
- `0x11` - File Transfer Data
- `0x12` - File Transfer End
- `0x13` - File Transfer ACK
- `0x20` - Stats Request
- `0x21` - Stats Response
- `0xFF` - Error (payload is the message)

## Channel Simulation (Communication Theory)

The server includes a **channel simulation** feature that demonstrates communication theory concepts:

### Metrics Calculated
| Metric | Formula | Description |
|--------|---------|-------------|
| **Shannon Capacity** | `C = B × log₂(1 + SNR)` | Theoretical maximum data rate |
| **BER** | `0.5 × exp(-SNR)` | Bit Error Rate (simplified model) |

### Options

| Server option | Default | Description |
|---------------|---------|-------------|
| `--snr <dB>` | 20 | Simulated signal-to-noise ratio |
| `--bandwidth <MHz>` | 1 | Channel bandwidth used for the Shannon capacity |
| `--no-bit-errors` | off | Keep received files intact |
| `--auto-detect` | off | Read the SNR from the WiFi card (`/proc/net/wireless`) and flip no bits; uses `--snr` if there is no reading |

The simulated channel does not slow the transfer down. The server prints the real TCP throughput next to the Shannon capacity for comparison, so on a fast network it can be higher than the capacity.

### Example Output
```
┌─ CHANNEL: SIMULATION MODE ──────────────────────────────┐
│  SNR:              20.0 dB                              │
│  Bandwidth:        1.00 MHz                             │
│  Shannon Capacity: 6.66 Mbps (theoretical max)          │
│  Theoretical BER:  1.86e-44                             │
│  Bit Errors:       ENABLED                              │
└──────────────────────────────────────────────────────────┘
```

### Testing Different Scenarios
| Scenario | `--snr` | Effect |
|----------|--------|--------|
| Excellent channel | 40 | No bit errors |
| Good channel | 20 | No bit errors in practice (BER about 1e-44) |
| Poor channel | 5 | Many bit errors, file corruption |

## Notes

- **Root privileges:** ICMP ping (`--ping`) and packet loss (`--packetloss`) require root because they use raw sockets
- **Server communication:** TCP-based ping and file transfer do NOT require root
- **Received files:** Server saves files to `./received_files/`, replacing a file with the same name. Incomplete transfers are deleted
- **No authentication:** The server listens on all interfaces and accepts files from anyone who can reach the port, so run it only on networks you trust
- **CSV logging:** Files are created automatically with headers; data is appended
- **Channel simulation:** Bit errors are on by default but only noticeable below about 12 dB; `--auto-detect` and `--no-bit-errors` turn them off

## Requirements

- C++ compiler with C++11 support (g++)
- Linux operating system
- Standard C++ libraries + POSIX system libraries (no external dependencies)
- Root privileges only for ICMP operations

**Libraries Used (all built-in, no external dependencies):**
- Standard C++: `<iostream>`, `<fstream>`, `<sstream>`, `<thread>`, `<mutex>`, `<atomic>`, `<chrono>`, `<random>`, `<vector>`, `<string>`, `<cmath>`, `<iomanip>`
- POSIX/Linux: `<sys/socket.h>`, `<netinet/in.h>`, `<netinet/ip_icmp.h>`, `<arpa/inet.h>`, `<unistd.h>`, `<sys/time.h>`

## Project Structure

```
network_monitor/
├── common.h              # Protocol, logging and formatting shared by both programs
├── network_monitor.cpp   # Client implementation
├── network_server.cpp    # Server implementation
└── compile.sh            # Build script
tests/
└── test_integration.py   # End-to-end tests
docs/
└── demo.tape             # Script that records the demo with VHS
```

## Tests

The tests need Python 3 and the compiled programs. Without root, the ICMP tests are skipped.

```bash
python3 tests/test_integration.py
```
