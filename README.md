# Network Performance Monitor

C++ implementation of a Network Performance Monitor with client-server architecture for monitoring bandwidth, latency, jitter, packet loss, and file transfer.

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

## Quick Start Demo

**Terminal 1 - Start Server:**
```bash
cd network_monitor
./netserver
```

**Terminal 2 - Test Connection:**
```bash
cd network_monitor
./netmonitor --connect localhost --server-ping --count 10
./netmonitor --connect localhost --send test.png
./netmonitor --connect localhost --server-stats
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

## Channel Simulation (Communication Theory)

The server includes a **channel simulation** feature that demonstrates communication theory concepts:

### Metrics Calculated
| Metric | Formula | Description |
|--------|---------|-------------|
| **Shannon Capacity** | `C = B × log₂(1 + SNR)` | Theoretical maximum data rate |
| **BER** | `0.5 × exp(-SNR)` | Bit Error Rate (simplified model) |
| **Efficiency** | `Actual / Shannon × 100%` | How close to theoretical max |

### Configuration Modes

Edit `network_server.cpp` (lines 47-73) to switch modes:

**SIMULATION MODE** (default) - Uses hardcoded values:
```cpp
constexpr bool AUTO_DETECT_NETWORK = false;  // Use simulation
constexpr double SNR_DB = 20.0;              // Signal-to-Noise Ratio in dB
constexpr double BANDWIDTH_HZ = 1000000.0;   // 1 MHz bandwidth
constexpr bool SIMULATE_BIT_ERRORS = true;   // Enable bit flipping
```

**AUTO-DETECT MODE** - Reads real WiFi signal from system:
```cpp
constexpr bool AUTO_DETECT_NETWORK = true;   // Read from /proc/net/wireless
```

### Example Output
```
┌─ CHANNEL: SIMULATION MODE ──────────────────────────────┐
│  SNR:              20.0 dB (hardcoded)                  │
│  Bandwidth:        1.00 MHz (hardcoded)                 │
│  Shannon Capacity: 6.66 Mbps (theoretical max)          │
│  Theoretical BER:  1.86e-44                             │
│  Bit Errors:       ENABLED                              │
└──────────────────────────────────────────────────────────┘
```

### Testing Different Scenarios
| Scenario | SNR_DB | Effect |
|----------|--------|--------|
| Excellent channel | 40 | Almost no bit errors |
| Good channel | 20 | Very few bit errors |
| Poor channel | 5 | Many bit errors, file corruption |

## Notes

- **Root privileges:** ICMP ping (`--ping`) and packet loss (`--packetloss`) require root because they use raw sockets
- **Server communication:** TCP-based ping and file transfer do NOT require root
- **Received files:** Server saves files to `./received_files/` directory
- **CSV logging:** Files are created automatically with headers; data is appended
- **Channel simulation:** Bit errors are simulated in SIMULATION mode; disabled in AUTO-DETECT mode (TCP guarantees delivery)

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
├── network_monitor.cpp   # Client implementation
├── network_server.cpp    # Server implementation
└── compile.sh            # Build script
```
