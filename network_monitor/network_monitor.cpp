// Network Performance Monitor - Client Component
// Monitors bandwidth, latency, jitter, packet loss, and communicates with server
//
// Compile: g++ -std=c++11 -o netmonitor network_monitor.cpp -pthread
// Run: ./netmonitor --help

#include <iostream>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <thread>
#include <cstring>
#include <sys/socket.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <errno.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <algorithm>
#include <cmath>
#include <ctime>
#include <string>
#include <map>
#include <vector>
#include <chrono>
#include <cstdlib>
#include <mutex>

// ============================================================================
// Constants
// ============================================================================

namespace Constants {
    // Buffer sizes
    constexpr int RECV_BUFFER_SIZE = 1024;
    constexpr int FILE_BUFFER_SIZE = 4096;
    constexpr int HEADER_SIZE = 256;
    
    // Network defaults
    constexpr int DEFAULT_SERVER_PORT = 8888;
    constexpr int DEFAULT_PING_TIMEOUT_MS = 1000;
    constexpr int DEFAULT_PACKET_COUNT = 10;
    constexpr int DEFAULT_MONITOR_INTERVAL_SEC = 1;
    
    // Timing constants
    constexpr int PACKET_DELAY_MS = 100;
    constexpr int BANDWIDTH_SAMPLE_SEC = 1;
    constexpr int SOCKET_TIMEOUT_SEC = 30;
    
    // Unit conversion
    constexpr double BITS_PER_BYTE = 8.0;
    constexpr double KILO = 1000.0;
    constexpr double MEGA = 1000000.0;
    
    // Protocol constants (must match server)
    constexpr char PROTOCOL_VERSION = 1;
    constexpr uint32_t MAGIC_NUMBER = 0x4E504D31;  // "NPM1"
    
    // Message types (must match server)
    enum class MessageType : uint8_t {
        PING_REQUEST = 0x01,
        PING_RESPONSE = 0x02,
        FILE_TRANSFER_START = 0x10,
        FILE_TRANSFER_DATA = 0x11,
        FILE_TRANSFER_END = 0x12,
        FILE_TRANSFER_ACK = 0x13,
        STATS_REQUEST = 0x20,
        STATS_RESPONSE = 0x21,
        ERROR = 0xFF
    };
}

// ============================================================================
// Logging System
// ============================================================================

enum class LogLevel : int {
    DEBUG = 0,
    INFO = 1,
    WARN = 2,
    ERROR = 3,
    NONE = 4
};

class Logger {
public:
    static Logger& getInstance() {
        static Logger instance;
        return instance;
    }
    
    void setLevel(LogLevel level) { 
        currentLevel_ = level; 
    }
    
    void setVerbose(bool verbose) { 
        currentLevel_ = verbose ? LogLevel::DEBUG : LogLevel::INFO; 
    }
    
    LogLevel getLevel() const { 
        return currentLevel_; 
    }
    
    bool isDebugEnabled() const {
        return currentLevel_ <= LogLevel::DEBUG;
    }
    
    void log(LogLevel level, const char* category, const std::string& message) {
        if (level < currentLevel_) return;
        
        std::lock_guard<std::mutex> lock(mutex_);
        
        const char* levelStr = nullptr;
        switch (level) {
            case LogLevel::DEBUG: levelStr = "DEBUG"; break;
            case LogLevel::INFO:  levelStr = "INFO "; break;
            case LogLevel::WARN:  levelStr = "WARN "; break;
            case LogLevel::ERROR: levelStr = "ERROR"; break;
            default: levelStr = "?????"; break;
        }
        
        std::cout << "[" << getTimestamp() << "] [" << levelStr << "] [" 
                  << category << "] " << message << std::endl;
    }
    
    void debug(const char* category, const std::string& message) {
        log(LogLevel::DEBUG, category, message);
    }
    
    void info(const char* category, const std::string& message) {
        log(LogLevel::INFO, category, message);
    }
    
    void warn(const char* category, const std::string& message) {
        log(LogLevel::WARN, category, message);
    }
    
    void error(const char* category, const std::string& message) {
        log(LogLevel::ERROR, category, message);
    }

private:
    Logger() : currentLevel_(LogLevel::INFO) {}
    
    std::string getTimestamp() {
        auto now = std::chrono::system_clock::now();
        auto time_t_now = std::chrono::system_clock::to_time_t(now);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()) % 1000;
        
        std::stringstream ss;
        ss << std::put_time(std::localtime(&time_t_now), "%H:%M:%S");
        ss << '.' << std::setfill('0') << std::setw(3) << ms.count();
        return ss.str();
    }
    
    LogLevel currentLevel_;
    std::mutex mutex_;
};

// Global logger reference
#define LOG Logger::getInstance()

// ============================================================================
// Protocol Header Structure (must match server)
// ============================================================================

#pragma pack(push, 1)
struct ProtocolHeader {
    uint32_t magic;
    uint8_t version;
    uint8_t message_type;
    uint32_t payload_size;
    uint32_t sequence_number;
    uint64_t timestamp;
};
#pragma pack(pop)

// ============================================================================
// Data Structures
// ============================================================================

struct InterfaceStats {
    std::string interface_name;
    unsigned long long bytes_received;
    unsigned long long bytes_sent;
    unsigned long long packets_received;
    unsigned long long packets_sent;
    std::chrono::steady_clock::time_point timestamp;
};

struct LatencyResult {
    double rtt_ms;
    bool success;
    std::string host;
};

struct PacketLossStats {
    int packets_sent;
    int packets_received;
    double loss_percentage;
    double min_rtt;
    double max_rtt;
    double avg_rtt;
    double jitter;
};

struct FileTransferResult {
    bool success;
    std::string filename;
    uint64_t bytes_sent;
    double duration_ms;
    double speed_bps;
};

// ============================================================================
// Utility Functions
// ============================================================================

uint64_t getCurrentTimestampMs() {
    auto now = std::chrono::system_clock::now();
    auto duration = now.time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
}

std::string getCurrentTimestamp() {
    auto now = std::chrono::system_clock::now();
    auto time_t_now = std::chrono::system_clock::to_time_t(now);
    std::stringstream ss;
    ss << std::put_time(std::localtime(&time_t_now), "%Y-%m-%d %H:%M:%S");
    return ss.str();
}

std::string formatBytes(uint64_t bytes) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    
    if (bytes >= 1024ULL * 1024 * 1024) {
        oss << (bytes / (1024.0 * 1024 * 1024)) << " GB";
    } else if (bytes >= 1024ULL * 1024) {
        oss << (bytes / (1024.0 * 1024)) << " MB";
    } else if (bytes >= 1024) {
        oss << (bytes / 1024.0) << " KB";
    } else {
        oss << bytes << " B";
    }
    return oss.str();
}

std::string formatPtr(const void* ptr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << reinterpret_cast<uintptr_t>(ptr);
    return oss.str();
}

std::string toHex(uint32_t value) {
    std::ostringstream oss;
    oss << std::hex << std::uppercase << value;
    return oss.str();
}

std::string getFilename(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    if (pos != std::string::npos) {
        return path.substr(pos + 1);
    }
    return path;
}

uint64_t getFileSize(const std::string& filename) {
    struct stat st;
    struct stat* st_ptr = &st;
    if (stat(filename.c_str(), st_ptr) == 0) {
        return st_ptr->st_size;
    }
    return 0;
}

// ============================================================================
// NetworkMonitor Class
// ============================================================================

class NetworkMonitor {
public:
    NetworkMonitor();
    ~NetworkMonitor();
    
    // Bandwidth monitoring
    bool detectInterfaces();
    std::vector<std::string> getAvailableInterfaces() const;
    bool readInterfaceStats(const std::string& interface, InterfaceStats* stats_ptr);
    void calculateBandwidth(const InterfaceStats* prev_ptr, const InterfaceStats* current_ptr,
                           double* download_bps_ptr, double* upload_bps_ptr);
    void displayBandwidth(const std::string& interface);
    bool getBandwidth(const std::string& interface, double* download_bps_ptr, double* upload_bps_ptr);
    void monitorBandwidthContinuous(const std::string& interface, int interval_seconds,
                                    const std::string& log_file);
    
    // ICMP Latency measurement
    LatencyResult measureLatency(const std::string& host, int timeout_ms);
    
    // Packet loss detection
    PacketLossStats detectPacketLoss(const std::string& host, int count);
    
    // Connection statistics
    void displayActiveConnections();
    bool getConnectionStats(int* tcp_total_ptr, int* tcp_established_ptr, int* udp_total_ptr);
    
    // Server communication (TCP-based)
    bool connectToServer(const std::string& host, int port);
    void disconnectFromServer();
    LatencyResult pingServer(int timeout_ms);
    LatencyResult pingServerMultiple(int count, int timeout_ms);
    FileTransferResult sendFile(const std::string& filepath);
    std::string getServerStats();
    
    // CSV logging
    bool logBandwidthToCSV(const std::string& filename, const std::string& interface, 
                          double download_bps, double upload_bps);
    bool logLatencyToCSV(const std::string& filename, const LatencyResult* result_ptr);
    bool logPacketLossToCSV(const std::string& filename, const std::string& host, 
                           const PacketLossStats* stats_ptr);
    bool logConnectionsToCSV(const std::string& filename, int tcp_total, int tcp_established, 
                            int udp_total);
    bool logFileTransferToCSV(const std::string& filename, const FileTransferResult* result_ptr);

private:
    std::vector<std::string> available_interfaces_;
    std::map<std::string, InterfaceStats> last_stats_;
    int server_socket_;
    int* socket_ptr_;
    std::string connected_server_;
    int connected_port_;
    uint32_t sequence_number_;
    
    // Buffers allocated with pointers
    char* recv_buffer_;
    char* file_buffer_;
    
    // Helper functions
    bool parseProcNetDev(std::map<std::string, InterfaceStats>* stats_ptr);
    double calculateTimeDiff(const std::chrono::steady_clock::time_point* start_ptr,
                            const std::chrono::steady_clock::time_point* end_ptr);
    
    // ICMP helpers
    unsigned short calculateChecksum(unsigned short* buffer_ptr, int length);
    bool resolveHostname(const std::string& hostname, struct sockaddr_in* addr_ptr);
    int createRawSocket();
    
    // Protocol helpers
    bool sendHeader(Constants::MessageType type, uint32_t payload_size);
    bool receiveHeader(ProtocolHeader* header_ptr, int timeout_ms);
    bool waitForAck(uint32_t expected_seq, int timeout_ms);
};

// ============================================================================
// NetworkMonitor Implementation
// ============================================================================

NetworkMonitor::NetworkMonitor() 
    : server_socket_(-1)
    , connected_port_(0)
    , sequence_number_(0)
    , recv_buffer_(nullptr)
    , file_buffer_(nullptr) {
    
    socket_ptr_ = &server_socket_;
    
    // Allocate buffers using pointers
    recv_buffer_ = new char[Constants::RECV_BUFFER_SIZE];
    file_buffer_ = new char[Constants::FILE_BUFFER_SIZE];
    
    LOG.debug("MEMORY", "Allocated recv_buffer at " + formatPtr(recv_buffer_) +
              " size=" + std::to_string(Constants::RECV_BUFFER_SIZE));
    LOG.debug("MEMORY", "Allocated file_buffer at " + formatPtr(file_buffer_) +
              " size=" + std::to_string(Constants::FILE_BUFFER_SIZE));
    
    detectInterfaces();
}

NetworkMonitor::~NetworkMonitor() {
    disconnectFromServer();
    
    // Free buffers
    if (recv_buffer_ != nullptr) {
        LOG.debug("MEMORY", "Freeing recv_buffer at " + formatPtr(recv_buffer_));
        delete[] recv_buffer_;
        recv_buffer_ = nullptr;
    }
    
    if (file_buffer_ != nullptr) {
        LOG.debug("MEMORY", "Freeing file_buffer at " + formatPtr(file_buffer_));
        delete[] file_buffer_;
        file_buffer_ = nullptr;
    }
}

// ----------------------------------------------------------------------------
// Interface Detection
// ----------------------------------------------------------------------------

bool NetworkMonitor::detectInterfaces() {
    available_interfaces_.clear();
    
    std::ifstream proc_file("/proc/net/dev");
    if (!proc_file.is_open()) {
        LOG.error("IFACE", "Unable to open /proc/net/dev");
        return false;
    }
    
    std::string line;
    std::getline(proc_file, line);
    std::getline(proc_file, line);
    
    while (std::getline(proc_file, line)) {
        std::istringstream iss(line);
        std::string interface;
        iss >> interface;
        
        if (!interface.empty() && interface.back() == ':') {
            interface.pop_back();
        }
        
        if (interface != "lo") {
            available_interfaces_.push_back(interface);
            LOG.debug("IFACE", "Detected interface: " + interface);
        }
    }
    
    proc_file.close();
    LOG.info("IFACE", "Found " + std::to_string(available_interfaces_.size()) + " interfaces");
    return !available_interfaces_.empty();
}

std::vector<std::string> NetworkMonitor::getAvailableInterfaces() const {
    return available_interfaces_;
}

// ----------------------------------------------------------------------------
// Bandwidth Monitoring
// ----------------------------------------------------------------------------

bool NetworkMonitor::parseProcNetDev(std::map<std::string, InterfaceStats>* stats_ptr) {
    std::ifstream proc_file("/proc/net/dev");
    if (!proc_file.is_open()) {
        LOG.error("IFACE", "Unable to open /proc/net/dev");
        return false;
    }
    
    LOG.debug("IFACE", "Parsing /proc/net/dev into map at " + formatPtr(stats_ptr));
    
    std::string line;
    std::getline(proc_file, line);
    std::getline(proc_file, line);
    
    auto current_time = std::chrono::steady_clock::now();
    
    while (std::getline(proc_file, line)) {
        std::istringstream iss(line);
        InterfaceStats stat;
        InterfaceStats* stat_ptr = &stat;
        
        iss >> stat_ptr->interface_name;
        
        if (!stat_ptr->interface_name.empty() && stat_ptr->interface_name.back() == ':') {
            stat_ptr->interface_name.pop_back();
        }
        
        iss >> stat_ptr->bytes_received >> stat_ptr->packets_received;
        
        unsigned long long temp;
        for (int i = 0; i < 6; i++) {
            iss >> temp;
        }
        
        iss >> stat_ptr->bytes_sent >> stat_ptr->packets_sent;
        stat_ptr->timestamp = current_time;
        
        (*stats_ptr)[stat_ptr->interface_name] = stat;
        
        LOG.debug("IFACE", "Parsed " + stat_ptr->interface_name + 
                  ": rx=" + std::to_string(stat_ptr->bytes_received) +
                  " tx=" + std::to_string(stat_ptr->bytes_sent));
    }
    
    proc_file.close();
    return true;
}

bool NetworkMonitor::readInterfaceStats(const std::string& interface, InterfaceStats* stats_ptr) {
    std::map<std::string, InterfaceStats> all_stats;
    std::map<std::string, InterfaceStats>* all_stats_ptr = &all_stats;
    
    if (!parseProcNetDev(all_stats_ptr)) {
        return false;
    }
    
    auto it = all_stats_ptr->find(interface);
    if (it == all_stats_ptr->end()) {
        LOG.error("IFACE", "Interface not found: " + interface);
        return false;
    }
    
    *stats_ptr = it->second;
    LOG.debug("IFACE", "Read stats for " + interface + " into " + formatPtr(stats_ptr));
    return true;
}

double NetworkMonitor::calculateTimeDiff(const std::chrono::steady_clock::time_point* start_ptr,
                                        const std::chrono::steady_clock::time_point* end_ptr) {
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(*end_ptr - *start_ptr);
    return duration.count() / Constants::KILO;
}

void NetworkMonitor::calculateBandwidth(const InterfaceStats* prev_ptr, const InterfaceStats* current_ptr,
                                       double* download_bps_ptr, double* upload_bps_ptr) {
    LOG.debug("BANDWIDTH", "Calculating bandwidth: prev=" + formatPtr(prev_ptr) +
              " current=" + formatPtr(current_ptr));
    
    const std::chrono::steady_clock::time_point* prev_time_ptr = &(prev_ptr->timestamp);
    const std::chrono::steady_clock::time_point* curr_time_ptr = &(current_ptr->timestamp);
    
    double time_diff = calculateTimeDiff(prev_time_ptr, curr_time_ptr);
    
    if (time_diff <= 0) {
        *download_bps_ptr = 0.0;
        *upload_bps_ptr = 0.0;
        return;
    }
    
    unsigned long long bytes_recv_diff = current_ptr->bytes_received - prev_ptr->bytes_received;
    unsigned long long bytes_sent_diff = current_ptr->bytes_sent - prev_ptr->bytes_sent;
    
    *download_bps_ptr = (bytes_recv_diff * Constants::BITS_PER_BYTE) / time_diff;
    *upload_bps_ptr = (bytes_sent_diff * Constants::BITS_PER_BYTE) / time_diff;
    
    LOG.debug("BANDWIDTH", "Result: download=" + std::to_string(*download_bps_ptr) +
              " upload=" + std::to_string(*upload_bps_ptr));
}

void NetworkMonitor::displayBandwidth(const std::string& interface) {
    InterfaceStats stats1, stats2;
    InterfaceStats* stats1_ptr = &stats1;
    InterfaceStats* stats2_ptr = &stats2;
    
    if (!readInterfaceStats(interface, stats1_ptr)) {
        LOG.error("BANDWIDTH", "Error reading interface: " + interface);
        return;
    }
    
    std::this_thread::sleep_for(std::chrono::seconds(Constants::BANDWIDTH_SAMPLE_SEC));
    
    if (!readInterfaceStats(interface, stats2_ptr)) {
        LOG.error("BANDWIDTH", "Error reading interface: " + interface);
        return;
    }
    
    double download_bps, upload_bps;
    double* download_ptr = &download_bps;
    double* upload_ptr = &upload_bps;
    
    calculateBandwidth(stats1_ptr, stats2_ptr, download_ptr, upload_ptr);
    
    std::cout << "Interface: " << interface << std::endl;
    std::cout << std::fixed << std::setprecision(2);
    
    if (*download_ptr > Constants::MEGA) {
        std::cout << "  Download: " << (*download_ptr / Constants::MEGA) << " Mbps" << std::endl;
    } else if (*download_ptr > Constants::KILO) {
        std::cout << "  Download: " << (*download_ptr / Constants::KILO) << " Kbps" << std::endl;
    } else {
        std::cout << "  Download: " << *download_ptr << " bps" << std::endl;
    }
    
    if (*upload_ptr > Constants::MEGA) {
        std::cout << "  Upload:   " << (*upload_ptr / Constants::MEGA) << " Mbps" << std::endl;
    } else if (*upload_ptr > Constants::KILO) {
        std::cout << "  Upload:   " << (*upload_ptr / Constants::KILO) << " Kbps" << std::endl;
    } else {
        std::cout << "  Upload:   " << *upload_ptr << " bps" << std::endl;
    }
}

bool NetworkMonitor::getBandwidth(const std::string& interface, double* download_bps_ptr, double* upload_bps_ptr) {
    InterfaceStats stats1, stats2;
    InterfaceStats* stats1_ptr = &stats1;
    InterfaceStats* stats2_ptr = &stats2;
    
    if (!readInterfaceStats(interface, stats1_ptr)) {
        return false;
    }
    
    std::this_thread::sleep_for(std::chrono::seconds(Constants::BANDWIDTH_SAMPLE_SEC));
    
    if (!readInterfaceStats(interface, stats2_ptr)) {
        return false;
    }
    
    calculateBandwidth(stats1_ptr, stats2_ptr, download_bps_ptr, upload_bps_ptr);
    return true;
}

void NetworkMonitor::monitorBandwidthContinuous(const std::string& interface, int interval_seconds,
                                                const std::string& log_file) {
    InterfaceStats prev_stats, current_stats;
    InterfaceStats* prev_ptr = &prev_stats;
    InterfaceStats* current_ptr = &current_stats;
    
    bool log_enabled = !log_file.empty();
    bool log_notice_shown = false;
    
    LOG.info("MONITOR", "Starting continuous monitoring for interface: " + interface);
    std::cout << "Press Ctrl+C to stop..." << std::endl << std::endl;
    
    if (!readInterfaceStats(interface, prev_ptr)) {
        LOG.error("MONITOR", "Unable to read interface " + interface);
        return;
    }
    
    while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(interval_seconds));
        
        if (!readInterfaceStats(interface, current_ptr)) {
            LOG.error("MONITOR", "Error reading interface stats");
            break;
        }
        
        double download_bps, upload_bps;
        double* download_ptr = &download_bps;
        double* upload_ptr = &upload_bps;
        
        calculateBandwidth(prev_ptr, current_ptr, download_ptr, upload_ptr);
        
        auto now = std::chrono::system_clock::now();
        auto time_t_now = std::chrono::system_clock::to_time_t(now);
        std::string time_str = std::ctime(&time_t_now);
        time_str.pop_back();
        
        std::cout << "[" << time_str << "] " << interface << " - ";
        std::cout << std::fixed << std::setprecision(2);
        
        if (*download_ptr > Constants::MEGA) {
            std::cout << "↓ " << (*download_ptr / Constants::MEGA) << " Mbps";
        } else if (*download_ptr > Constants::KILO) {
            std::cout << "↓ " << (*download_ptr / Constants::KILO) << " Kbps";
        } else {
            std::cout << "↓ " << *download_ptr << " bps";
        }
        
        std::cout << " | ";
        
        if (*upload_ptr > Constants::MEGA) {
            std::cout << "↑ " << (*upload_ptr / Constants::MEGA) << " Mbps";
        } else if (*upload_ptr > Constants::KILO) {
            std::cout << "↑ " << (*upload_ptr / Constants::KILO) << " Kbps";
        } else {
            std::cout << "↑ " << *upload_ptr << " bps";
        }
        
        std::cout << std::endl;
        
        if (log_enabled) {
            if (logBandwidthToCSV(log_file, interface, *download_ptr, *upload_ptr) && !log_notice_shown) {
                LOG.info("CSV", "Logging to: " + log_file);
                log_notice_shown = true;
            }
        }
        
        *prev_ptr = *current_ptr;
    }
}

// ----------------------------------------------------------------------------
// ICMP Latency Measurement
// ----------------------------------------------------------------------------

unsigned short NetworkMonitor::calculateChecksum(unsigned short* buffer_ptr, int length) {
    unsigned long sum = 0;
    unsigned short* ptr = buffer_ptr;
    
    LOG.debug("CHECKSUM", "Calculating checksum for buffer at " + formatPtr(buffer_ptr) +
              " length=" + std::to_string(length));
    
    while (length > 1) {
        sum += *ptr++;
        length -= 2;
    }
    
    if (length > 0) {
        sum += *(reinterpret_cast<unsigned char*>(ptr));
    }
    
    while (sum >> 16) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    
    return static_cast<unsigned short>(~sum);
}

bool NetworkMonitor::resolveHostname(const std::string& hostname, struct sockaddr_in* addr_ptr) {
    LOG.debug("DNS", "Resolving hostname: " + hostname + " into " + formatPtr(addr_ptr));
    
    if (inet_addr(hostname.c_str()) != INADDR_NONE) {
        addr_ptr->sin_addr.s_addr = inet_addr(hostname.c_str());
        addr_ptr->sin_family = AF_INET;
        LOG.debug("DNS", "Resolved as IP address directly");
        return true;
    }
    
    struct hostent* host_entry = gethostbyname(hostname.c_str());
    struct hostent** host_entry_ptr = &host_entry;
    
    if (*host_entry_ptr == nullptr) {
        LOG.error("DNS", "Failed to resolve hostname: " + hostname);
        return false;
    }
    
    addr_ptr->sin_family = AF_INET;
    addr_ptr->sin_addr = *(reinterpret_cast<struct in_addr*>((*host_entry_ptr)->h_addr_list[0]));
    
    LOG.debug("DNS", "Resolved " + hostname + " to " + inet_ntoa(addr_ptr->sin_addr));
    return true;
}

int NetworkMonitor::createRawSocket() {
    int sock = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (sock < 0) {
        LOG.error("SOCKET", "Failed to create raw socket: " + std::string(strerror(errno)));
        return -1;
    }
    
    LOG.debug("SOCKET", "Created raw socket fd=" + std::to_string(sock));
    
    struct timeval tv;
    struct timeval* tv_ptr = &tv;
    tv_ptr->tv_sec = 1;
    tv_ptr->tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, tv_ptr, sizeof(struct timeval));
    
    return sock;
}

LatencyResult NetworkMonitor::measureLatency(const std::string& host, int timeout_ms) {
    LatencyResult result;
    LatencyResult* result_ptr = &result;
    
    result_ptr->host = host;
    result_ptr->success = false;
    result_ptr->rtt_ms = 0.0;
    
    LOG.info("PING", "Measuring latency to " + host);
    
    struct sockaddr_in dest_addr;
    struct sockaddr_in* dest_addr_ptr = &dest_addr;
    memset(dest_addr_ptr, 0, sizeof(struct sockaddr_in));
    
    if (!resolveHostname(host, dest_addr_ptr)) {
        return result;
    }
    
    int sock = createRawSocket();
    if (sock < 0) {
        LOG.error("PING", "Root privileges required for ICMP");
        return result;
    }
    
    // Build ICMP packet using pointers
    struct icmphdr icmp_hdr;
    struct icmphdr* icmp_ptr = &icmp_hdr;
    memset(icmp_ptr, 0, sizeof(struct icmphdr));
    
    icmp_ptr->type = ICMP_ECHO;
    icmp_ptr->code = 0;
    icmp_ptr->un.echo.id = getpid() & 0xFFFF;
    icmp_ptr->un.echo.sequence = 1;
    icmp_ptr->checksum = 0;
    icmp_ptr->checksum = calculateChecksum(reinterpret_cast<unsigned short*>(icmp_ptr), 
                                           sizeof(struct icmphdr));
    
    LOG.debug("ICMP", "Built ICMP packet at " + formatPtr(icmp_ptr) +
              " type=" + std::to_string(icmp_ptr->type) +
              " id=" + std::to_string(icmp_ptr->un.echo.id));
    
    auto send_time = std::chrono::steady_clock::now();
    
    ssize_t sent = sendto(sock, icmp_ptr, sizeof(struct icmphdr), 0,
                          reinterpret_cast<struct sockaddr*>(dest_addr_ptr), 
                          sizeof(struct sockaddr_in));
    
    if (sent < 0) {
        LOG.error("ICMP", "Failed to send packet: " + std::string(strerror(errno)));
        close(sock);
        return result;
    }
    
    LOG.debug("ICMP", "Sent " + std::to_string(sent) + " bytes");
    
    // Set receive timeout
    struct timeval tv;
    struct timeval* tv_ptr = &tv;
    tv_ptr->tv_sec = timeout_ms / 1000;
    tv_ptr->tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, tv_ptr, sizeof(struct timeval));
    
    // Receive into buffer using pointer
    struct sockaddr_in recv_addr;
    struct sockaddr_in* recv_addr_ptr = &recv_addr;
    socklen_t addr_len = sizeof(struct sockaddr_in);
    socklen_t* addr_len_ptr = &addr_len;
    
    ssize_t received = recvfrom(sock, recv_buffer_, Constants::RECV_BUFFER_SIZE, 0,
                                reinterpret_cast<struct sockaddr*>(recv_addr_ptr), 
                                addr_len_ptr);
    
    auto recv_time = std::chrono::steady_clock::now();
    close(sock);
    
    if (received < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            LOG.warn("ICMP", "Timeout waiting for reply from " + host);
        } else {
            LOG.error("ICMP", "Failed to receive reply: " + std::string(strerror(errno)));
        }
        return result;
    }
    
    LOG.debug("ICMP", "Received " + std::to_string(received) + " bytes into " + formatPtr(recv_buffer_));
    
    // Parse IP header using pointer arithmetic
    struct iphdr* ip_hdr_ptr = reinterpret_cast<struct iphdr*>(recv_buffer_);
    int ip_header_len = ip_hdr_ptr->ihl * 4;
    
    LOG.debug("ICMP", "IP header length: " + std::to_string(ip_header_len));
    
    if (received < static_cast<ssize_t>(ip_header_len + sizeof(struct icmphdr))) {
        LOG.error("ICMP", "Received packet too short");
        return result;
    }
    
    // Get ICMP header using pointer arithmetic
    struct icmphdr* recv_icmp_ptr = reinterpret_cast<struct icmphdr*>(recv_buffer_ + ip_header_len);
    
    LOG.debug("ICMP", "Received ICMP at " + formatPtr(recv_icmp_ptr) +
              " type=" + std::to_string(recv_icmp_ptr->type) +
              " id=" + std::to_string(recv_icmp_ptr->un.echo.id));
    
    if (recv_icmp_ptr->type == ICMP_ECHOREPLY && 
        recv_icmp_ptr->un.echo.id == (getpid() & 0xFFFF)) {
        auto duration = std::chrono::duration_cast<std::chrono::microseconds>(recv_time - send_time);
        result_ptr->rtt_ms = duration.count() / Constants::KILO;
        result_ptr->success = true;
        LOG.info("PING", "Reply from " + host + ": " + 
                 std::to_string(result_ptr->rtt_ms) + " ms");
    } else {
        LOG.warn("ICMP", "Unexpected packet type: " + std::to_string(recv_icmp_ptr->type));
    }
    
    return result;
}

// ----------------------------------------------------------------------------
// Packet Loss Detection
// ----------------------------------------------------------------------------

PacketLossStats NetworkMonitor::detectPacketLoss(const std::string& host, int count) {
    PacketLossStats stats;
    PacketLossStats* stats_ptr = &stats;
    
    stats_ptr->packets_sent = 0;
    stats_ptr->packets_received = 0;
    stats_ptr->loss_percentage = 0.0;
    stats_ptr->min_rtt = 0.0;
    stats_ptr->max_rtt = 0.0;
    stats_ptr->avg_rtt = 0.0;
    stats_ptr->jitter = 0.0;
    
    LOG.info("PKTLOSS", "Starting packet loss test to " + host + " count=" + std::to_string(count));
    
    struct sockaddr_in dest_addr;
    struct sockaddr_in* dest_addr_ptr = &dest_addr;
    memset(dest_addr_ptr, 0, sizeof(struct sockaddr_in));
    
    if (!resolveHostname(host, dest_addr_ptr)) {
        return stats;
    }
    
    int sock = createRawSocket();
    if (sock < 0) {
        LOG.error("PKTLOSS", "Root privileges required");
        return stats;
    }
    
    struct timeval tv;
    struct timeval* tv_ptr = &tv;
    tv_ptr->tv_sec = 1;
    tv_ptr->tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, tv_ptr, sizeof(struct timeval));
    
    std::vector<double> rtt_values;
    std::vector<double>* rtt_ptr = &rtt_values;
    
    int pid = getpid() & 0xFFFF;
    stats_ptr->packets_sent = count;
    
    std::cout << "Pinging " << host << " with " << count << " packets..." << std::endl;
    
    for (int seq = 1; seq <= count; seq++) {
        struct icmphdr icmp_hdr;
        struct icmphdr* icmp_ptr = &icmp_hdr;
        memset(icmp_ptr, 0, sizeof(struct icmphdr));
        
        icmp_ptr->type = ICMP_ECHO;
        icmp_ptr->code = 0;
        icmp_ptr->un.echo.id = pid;
        icmp_ptr->un.echo.sequence = seq;
        icmp_ptr->checksum = 0;
        icmp_ptr->checksum = calculateChecksum(reinterpret_cast<unsigned short*>(icmp_ptr), 
                                               sizeof(struct icmphdr));
        
        auto send_time = std::chrono::steady_clock::now();
        
        ssize_t sent = sendto(sock, icmp_ptr, sizeof(struct icmphdr), 0,
                              reinterpret_cast<struct sockaddr*>(dest_addr_ptr), 
                              sizeof(struct sockaddr_in));
        
        if (sent < 0) {
            LOG.warn("PKTLOSS", "Failed to send packet " + std::to_string(seq));
            continue;
        }
        
        struct sockaddr_in recv_addr;
        socklen_t addr_len = sizeof(struct sockaddr_in);
        
        ssize_t received = recvfrom(sock, recv_buffer_, Constants::RECV_BUFFER_SIZE, 0,
                                    reinterpret_cast<struct sockaddr*>(&recv_addr), &addr_len);
        
        auto recv_time = std::chrono::steady_clock::now();
        
        if (received > 0) {
            struct iphdr* ip_hdr_ptr = reinterpret_cast<struct iphdr*>(recv_buffer_);
            int ip_header_len = ip_hdr_ptr->ihl * 4;
            
            if (received >= static_cast<ssize_t>(ip_header_len + sizeof(struct icmphdr))) {
                struct icmphdr* recv_icmp_ptr = reinterpret_cast<struct icmphdr*>(recv_buffer_ + ip_header_len);
                
                if (recv_icmp_ptr->type == ICMP_ECHOREPLY && 
                    recv_icmp_ptr->un.echo.id == pid &&
                    recv_icmp_ptr->un.echo.sequence == seq) {
                    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(recv_time - send_time);
                    double rtt_ms = duration.count() / Constants::KILO;
                    rtt_ptr->push_back(rtt_ms);
                    stats_ptr->packets_received++;
                    
                    std::cout << "  Packet " << seq << ": " << std::fixed << std::setprecision(2) 
                              << rtt_ms << " ms" << std::endl;
                    
                    LOG.debug("PKTLOSS", "Packet " + std::to_string(seq) + " RTT=" + std::to_string(rtt_ms));
                }
            }
        } else {
            LOG.debug("PKTLOSS", "Packet " + std::to_string(seq) + " timeout");
        }
        
        std::this_thread::sleep_for(std::chrono::milliseconds(Constants::PACKET_DELAY_MS));
    }
    
    close(sock);
    
    // Calculate statistics using pointers
    if (stats_ptr->packets_received > 0) {
        stats_ptr->loss_percentage = ((count - stats_ptr->packets_received) * 100.0) / count;
        
        double* min_ptr = &stats_ptr->min_rtt;
        double* max_ptr = &stats_ptr->max_rtt;
        double* avg_ptr = &stats_ptr->avg_rtt;
        double* jitter_ptr = &stats_ptr->jitter;
        
        *min_ptr = *std::min_element(rtt_ptr->begin(), rtt_ptr->end());
        *max_ptr = *std::max_element(rtt_ptr->begin(), rtt_ptr->end());
        
        double sum = 0.0;
        for (size_t i = 0; i < rtt_ptr->size(); i++) {
            double* rtt_val_ptr = &((*rtt_ptr)[i]);
            sum += *rtt_val_ptr;
        }
        *avg_ptr = sum / rtt_ptr->size();
        
        if (rtt_ptr->size() > 1) {
            double variance = 0.0;
            for (size_t i = 0; i < rtt_ptr->size(); i++) {
                double* rtt_val_ptr = &((*rtt_ptr)[i]);
                double diff = *rtt_val_ptr - *avg_ptr;
                variance += diff * diff;
            }
            variance /= rtt_ptr->size();
            *jitter_ptr = std::sqrt(variance);
        }
        
        LOG.info("PKTLOSS", "Statistics: loss=" + std::to_string(stats_ptr->loss_percentage) +
                 "% min=" + std::to_string(*min_ptr) +
                 " max=" + std::to_string(*max_ptr) +
                 " avg=" + std::to_string(*avg_ptr) +
                 " jitter=" + std::to_string(*jitter_ptr));
    } else {
        stats_ptr->loss_percentage = 100.0;
        LOG.warn("PKTLOSS", "100% packet loss");
    }
    
    return stats;
}

// ----------------------------------------------------------------------------
// Connection Statistics
// ----------------------------------------------------------------------------

void NetworkMonitor::displayActiveConnections() {
    std::cout << "Active Network Connections" << std::endl;
    std::cout << "==========================" << std::endl << std::endl;
    
    int tcp_count = 0;
    int udp_count = 0;
    int tcp_established = 0;
    
    int* tcp_count_ptr = &tcp_count;
    int* udp_count_ptr = &udp_count;
    int* tcp_established_ptr = &tcp_established;
    
    getConnectionStats(tcp_count_ptr, tcp_established_ptr, udp_count_ptr);
    
    std::cout << "TCP Connections:" << std::endl;
    std::cout << "  Total: " << *tcp_count_ptr << std::endl;
    std::cout << "  Established: " << *tcp_established_ptr << std::endl;
    std::cout << std::endl;
    std::cout << "UDP Connections:" << std::endl;
    std::cout << "  Total: " << *udp_count_ptr << std::endl;
    std::cout << std::endl;
    std::cout << "Total Active Connections: " << (*tcp_count_ptr + *udp_count_ptr) << std::endl;
}

bool NetworkMonitor::getConnectionStats(int* tcp_total_ptr, int* tcp_established_ptr, int* udp_total_ptr) {
    *tcp_total_ptr = 0;
    *tcp_established_ptr = 0;
    *udp_total_ptr = 0;
    
    LOG.debug("CONN", "Reading connection stats into tcp=" + formatPtr(tcp_total_ptr) +
              " established=" + formatPtr(tcp_established_ptr) + " udp=" + formatPtr(udp_total_ptr));
    
    std::ifstream tcp_file("/proc/net/tcp");
    if (tcp_file.is_open()) {
        std::string line;
        std::getline(tcp_file, line);
        
        while (std::getline(tcp_file, line)) {
            if (line.empty()) continue;
            
            std::istringstream iss(line);
            std::string sl, local_address, rem_address, st;
            iss >> sl >> local_address >> rem_address >> st;
            
            if (!st.empty()) {
                int state = std::stoi(st, nullptr, 16);
                (*tcp_total_ptr)++;
                if (state == 0x01) {
                    (*tcp_established_ptr)++;
                }
            }
        }
        tcp_file.close();
    }
    
    std::ifstream udp_file("/proc/net/udp");
    if (udp_file.is_open()) {
        std::string line;
        std::getline(udp_file, line);
        
        while (std::getline(udp_file, line)) {
            if (line.empty()) continue;
            (*udp_total_ptr)++;
        }
        udp_file.close();
    }
    
    LOG.debug("CONN", "Stats: tcp_total=" + std::to_string(*tcp_total_ptr) +
              " tcp_established=" + std::to_string(*tcp_established_ptr) +
              " udp_total=" + std::to_string(*udp_total_ptr));
    
    return true;
}

// ----------------------------------------------------------------------------
// Server Communication (TCP-based)
// ----------------------------------------------------------------------------

bool NetworkMonitor::connectToServer(const std::string& host, int port) {
    if (*socket_ptr_ >= 0) {
        disconnectFromServer();
    }
    
    LOG.info("SERVER", "Connecting to " + host + ":" + std::to_string(port));
    
    *socket_ptr_ = socket(AF_INET, SOCK_STREAM, 0);
    if (*socket_ptr_ < 0) {
        LOG.error("SOCKET", "Failed to create socket: " + std::string(strerror(errno)));
        return false;
    }
    
    LOG.debug("SOCKET", "Created TCP socket fd=" + std::to_string(*socket_ptr_) +
              " at " + formatPtr(socket_ptr_));
    
    struct sockaddr_in server_addr;
    struct sockaddr_in* server_addr_ptr = &server_addr;
    memset(server_addr_ptr, 0, sizeof(struct sockaddr_in));
    server_addr_ptr->sin_family = AF_INET;
    server_addr_ptr->sin_port = htons(port);
    
    if (!resolveHostname(host, server_addr_ptr)) {
        close(*socket_ptr_);
        *socket_ptr_ = -1;
        return false;
    }
    
    if (connect(*socket_ptr_, reinterpret_cast<struct sockaddr*>(server_addr_ptr), 
                sizeof(struct sockaddr_in)) < 0) {
        LOG.error("SERVER", "Failed to connect: " + std::string(strerror(errno)));
        close(*socket_ptr_);
        *socket_ptr_ = -1;
        return false;
    }
    
    // Set socket timeout
    struct timeval tv;
    struct timeval* tv_ptr = &tv;
    tv_ptr->tv_sec = Constants::SOCKET_TIMEOUT_SEC;
    tv_ptr->tv_usec = 0;
    setsockopt(*socket_ptr_, SOL_SOCKET, SO_RCVTIMEO, tv_ptr, sizeof(struct timeval));
    setsockopt(*socket_ptr_, SOL_SOCKET, SO_SNDTIMEO, tv_ptr, sizeof(struct timeval));
    
    connected_server_ = host;
    connected_port_ = port;
    sequence_number_ = 0;
    
    LOG.info("SERVER", "Connected successfully");
    std::cout << "Connected to server: " << host << ":" << port << std::endl;
    return true;
}

void NetworkMonitor::disconnectFromServer() {
    if (*socket_ptr_ >= 0) {
        LOG.debug("SOCKET", "Closing server socket fd=" + std::to_string(*socket_ptr_));
        close(*socket_ptr_);
        *socket_ptr_ = -1;
        connected_server_.clear();
        connected_port_ = 0;
    }
}

bool NetworkMonitor::sendHeader(Constants::MessageType type, uint32_t payload_size) {
    ProtocolHeader header;
    ProtocolHeader* header_ptr = &header;
    
    header_ptr->magic = Constants::MAGIC_NUMBER;
    header_ptr->version = Constants::PROTOCOL_VERSION;
    header_ptr->message_type = static_cast<uint8_t>(type);
    header_ptr->payload_size = payload_size;
    header_ptr->sequence_number = ++sequence_number_;
    header_ptr->timestamp = getCurrentTimestampMs();
    
    LOG.debug("PROTO", "Sending header from " + formatPtr(header_ptr) +
              " type=0x" + toHex(header_ptr->message_type) +
              " seq=" + std::to_string(header_ptr->sequence_number) +
              " payload=" + std::to_string(payload_size));
    
    ssize_t sent = send(*socket_ptr_, header_ptr, sizeof(ProtocolHeader), 0);
    return sent == sizeof(ProtocolHeader);
}

bool NetworkMonitor::receiveHeader(ProtocolHeader* header_ptr, int timeout_ms) {
    struct timeval tv;
    struct timeval* tv_ptr = &tv;
    tv_ptr->tv_sec = timeout_ms / 1000;
    tv_ptr->tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(*socket_ptr_, SOL_SOCKET, SO_RCVTIMEO, tv_ptr, sizeof(struct timeval));
    
    LOG.debug("PROTO", "Receiving header into " + formatPtr(header_ptr));
    
    ssize_t received = recv(*socket_ptr_, header_ptr, sizeof(ProtocolHeader), MSG_WAITALL);
    
    if (received != sizeof(ProtocolHeader)) {
        LOG.warn("PROTO", "Incomplete header received: " + std::to_string(received) + " bytes");
        return false;
    }
    
    uint32_t* magic_ptr = &(header_ptr->magic);
    LOG.debug("PROTO", "Received header magic=0x" + toHex(*magic_ptr) +
              " type=0x" + toHex(header_ptr->message_type) +
              " seq=" + std::to_string(header_ptr->sequence_number));
    
    return *magic_ptr == Constants::MAGIC_NUMBER;
}

bool NetworkMonitor::waitForAck(uint32_t expected_seq, int timeout_ms) {
    ProtocolHeader response;
    ProtocolHeader* response_ptr = &response;
    
    if (!receiveHeader(response_ptr, timeout_ms)) {
        return false;
    }
    
    bool is_ack = response_ptr->message_type == static_cast<uint8_t>(Constants::MessageType::FILE_TRANSFER_ACK);
    bool seq_match = response_ptr->sequence_number == expected_seq;
    
    LOG.debug("PROTO", "ACK check: is_ack=" + std::to_string(is_ack) +
              " seq_match=" + std::to_string(seq_match));
    
    return is_ack && seq_match;
}

LatencyResult NetworkMonitor::pingServer(int timeout_ms) {
    LatencyResult result;
    LatencyResult* result_ptr = &result;
    
    result_ptr->host = connected_server_;
    result_ptr->success = false;
    result_ptr->rtt_ms = 0.0;
    
    if (*socket_ptr_ < 0) {
        LOG.error("SERVER", "Not connected to server");
        return result;
    }
    
    auto send_time = std::chrono::steady_clock::now();
    
    if (!sendHeader(Constants::MessageType::PING_REQUEST, 0)) {
        LOG.error("SERVER", "Failed to send ping request");
        return result;
    }
    
    ProtocolHeader response;
    ProtocolHeader* response_ptr = &response;
    
    if (!receiveHeader(response_ptr, timeout_ms)) {
        LOG.warn("SERVER", "Ping timeout or invalid response");
        return result;
    }
    
    auto recv_time = std::chrono::steady_clock::now();
    
    if (response_ptr->message_type == static_cast<uint8_t>(Constants::MessageType::PING_RESPONSE)) {
        auto duration = std::chrono::duration_cast<std::chrono::microseconds>(recv_time - send_time);
        result_ptr->rtt_ms = duration.count() / Constants::KILO;
        result_ptr->success = true;
        LOG.debug("SERVER", "Ping response: " + std::to_string(result_ptr->rtt_ms) + " ms");
    }
    
    return result;
}

LatencyResult NetworkMonitor::pingServerMultiple(int count, int timeout_ms) {
    std::vector<double> rtt_values;
    std::vector<double>* rtt_ptr = &rtt_values;
    
    std::cout << "Pinging server " << connected_server_ << ":" << connected_port_ 
              << " with " << count << " packets..." << std::endl;
    
    LOG.info("SERVER", "Starting multi-ping count=" + std::to_string(count));
    
    for (int i = 1; i <= count; i++) {
        LatencyResult ping = pingServer(timeout_ms);
        LatencyResult* ping_ptr = &ping;
        
        if (ping_ptr->success) {
            rtt_ptr->push_back(ping_ptr->rtt_ms);
            std::cout << "  Packet " << i << ": " << std::fixed << std::setprecision(2) 
                      << ping_ptr->rtt_ms << " ms" << std::endl;
        } else {
            std::cout << "  Packet " << i << ": timeout" << std::endl;
        }
        
        if (i < count) {
            std::this_thread::sleep_for(std::chrono::milliseconds(Constants::PACKET_DELAY_MS));
        }
    }
    
    LatencyResult result;
    LatencyResult* result_ptr = &result;
    result_ptr->host = connected_server_;
    
    if (!rtt_ptr->empty()) {
        double sum = 0;
        for (size_t i = 0; i < rtt_ptr->size(); i++) {
            double* val_ptr = &((*rtt_ptr)[i]);
            sum += *val_ptr;
        }
        result_ptr->rtt_ms = sum / rtt_ptr->size();
        result_ptr->success = true;
        
        double min_rtt = *std::min_element(rtt_ptr->begin(), rtt_ptr->end());
        double max_rtt = *std::max_element(rtt_ptr->begin(), rtt_ptr->end());
        
        std::cout << std::endl << "Statistics:" << std::endl;
        std::cout << "  Sent: " << count << ", Received: " << rtt_ptr->size() 
                  << ", Lost: " << (count - rtt_ptr->size()) 
                  << " (" << std::fixed << std::setprecision(1) 
                  << ((count - rtt_ptr->size()) * 100.0 / count) << "% loss)" << std::endl;
        std::cout << "  Min: " << min_rtt << " ms"
                  << ", Max: " << max_rtt << " ms"
                  << ", Avg: " << result_ptr->rtt_ms << " ms" << std::endl;
        
        LOG.info("SERVER", "Multi-ping complete: avg=" + std::to_string(result_ptr->rtt_ms) +
                 " loss=" + std::to_string((count - rtt_ptr->size()) * 100.0 / count) + "%");
    } else {
        result_ptr->success = false;
        result_ptr->rtt_ms = 0;
        std::cout << "All packets lost." << std::endl;
        LOG.warn("SERVER", "Multi-ping: 100% packet loss");
    }
    
    return result;
}

FileTransferResult NetworkMonitor::sendFile(const std::string& filepath) {
    FileTransferResult result;
    FileTransferResult* result_ptr = &result;
    
    result_ptr->success = false;
    result_ptr->filename = getFilename(filepath);
    result_ptr->bytes_sent = 0;
    result_ptr->duration_ms = 0;
    result_ptr->speed_bps = 0;
    
    if (*socket_ptr_ < 0) {
        LOG.error("FILE", "Not connected to server");
        return result;
    }
    
    LOG.info("FILE", "Starting file transfer: " + filepath);
    
    // Open file
    std::ifstream file(filepath, std::ios::binary);
    if (!file.is_open()) {
        LOG.error("FILE", "Cannot open file: " + filepath);
        return result;
    }
    
    uint64_t file_size = getFileSize(filepath);
    std::cout << "Sending file: " << result_ptr->filename << " (" << formatBytes(file_size) << ")" << std::endl;
    
    LOG.debug("FILE", "File size: " + std::to_string(file_size) + " bytes");
    
    auto start_time = std::chrono::steady_clock::now();
    
    // Send FILE_TRANSFER_START with file size and filename
    // Payload format: [8 bytes file_size][filename...]
    size_t payload_size = sizeof(uint64_t) + result_ptr->filename.size();
    
    // Build payload: file_size + filename
    char* start_payload = new char[payload_size];
    char* payload_ptr = start_payload;
    
    // Copy file size (8 bytes)
    uint64_t* size_ptr = reinterpret_cast<uint64_t*>(payload_ptr);
    *size_ptr = file_size;
    
    // Copy filename after size
    char* filename_dest_ptr = payload_ptr + sizeof(uint64_t);
    memcpy(filename_dest_ptr, result_ptr->filename.c_str(), result_ptr->filename.size());
    
    LOG.debug("FILE", "Sending start payload: size=" + std::to_string(file_size) + 
              " filename=" + result_ptr->filename + " payload_ptr=" + formatPtr(payload_ptr));
    
    if (!sendHeader(Constants::MessageType::FILE_TRANSFER_START, payload_size)) {
        LOG.error("FILE", "Failed to send transfer start header");
        delete[] start_payload;
        return result;
    }
    
    if (send(*socket_ptr_, payload_ptr, payload_size, 0) < 0) {
        LOG.error("FILE", "Failed to send start payload");
        delete[] start_payload;
        return result;
    }
    
    delete[] start_payload;
    
    // Wait for ACK
    if (!waitForAck(sequence_number_, Constants::DEFAULT_PING_TIMEOUT_MS * 5)) {
        LOG.error("FILE", "Server did not acknowledge transfer start");
        return result;
    }
    
    LOG.debug("FILE", "Server acknowledged transfer start");
    
    // Send file data in chunks using file_buffer_ pointer
    uint64_t total_sent = 0;
    uint32_t chunk_count = 0;
    
    while (file.good() && !file.eof()) {
        file.read(file_buffer_, Constants::FILE_BUFFER_SIZE);
        std::streamsize bytes_read = file.gcount();
        
        if (bytes_read > 0) {
            LOG.debug("FILE", "Read " + std::to_string(bytes_read) + 
                      " bytes into " + formatPtr(file_buffer_));
            
            if (!sendHeader(Constants::MessageType::FILE_TRANSFER_DATA, bytes_read)) {
                LOG.error("FILE", "Failed to send data header");
                return result;
            }
            
            ssize_t sent = send(*socket_ptr_, file_buffer_, bytes_read, 0);
            if (sent < 0) {
                LOG.error("FILE", "Failed to send file data: " + std::string(strerror(errno)));
                return result;
            }
            
            total_sent += sent;
            chunk_count++;
            
            LOG.debug("FILE", "Sent chunk " + std::to_string(chunk_count) +
                      " bytes=" + std::to_string(sent) + " total=" + std::to_string(total_sent));
            
            // Wait for ACK
            if (!waitForAck(sequence_number_, Constants::DEFAULT_PING_TIMEOUT_MS * 5)) {
                LOG.error("FILE", "Server did not acknowledge data chunk");
                return result;
            }
            
            // Progress indicator
            double progress = (total_sent * 100.0) / file_size;
            std::cout << "\r  Progress: " << std::fixed << std::setprecision(1) 
                      << progress << "% (" << formatBytes(total_sent) << "/" 
                      << formatBytes(file_size) << ")" << std::flush;
        }
    }
    
    file.close();
    std::cout << std::endl;
    
    // Send FILE_TRANSFER_END
    if (!sendHeader(Constants::MessageType::FILE_TRANSFER_END, 0)) {
        LOG.error("FILE", "Failed to send transfer end");
        return result;
    }
    
    // Wait for final ACK
    if (!waitForAck(sequence_number_, Constants::DEFAULT_PING_TIMEOUT_MS * 5)) {
        LOG.warn("FILE", "Server did not acknowledge transfer end");
    }
    
    auto end_time = std::chrono::steady_clock::now();
    result_ptr->duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        end_time - start_time).count();
    result_ptr->bytes_sent = total_sent;
    result_ptr->speed_bps = (result_ptr->duration_ms > 0) 
        ? (total_sent * Constants::BITS_PER_BYTE * Constants::KILO / result_ptr->duration_ms) 
        : 0;
    result_ptr->success = true;
    
    std::cout << "File transfer complete:" << std::endl;
    std::cout << "  Bytes sent: " << formatBytes(total_sent) << std::endl;
    std::cout << "  Duration: " << result_ptr->duration_ms << " ms" << std::endl;
    std::cout << "  Speed: " << formatBytes(static_cast<uint64_t>(result_ptr->speed_bps / Constants::BITS_PER_BYTE)) 
              << "/s" << std::endl;
    
    LOG.info("FILE", "Transfer complete: " + std::to_string(total_sent) + " bytes in " +
             std::to_string(result_ptr->duration_ms) + "ms");
    
    return result;
}

std::string NetworkMonitor::getServerStats() {
    if (*socket_ptr_ < 0) {
        return "Error: Not connected to server";
    }
    
    LOG.info("SERVER", "Requesting server statistics");
    
    if (!sendHeader(Constants::MessageType::STATS_REQUEST, 0)) {
        return "Error: Failed to send stats request";
    }
    
    ProtocolHeader response;
    ProtocolHeader* response_ptr = &response;
    
    if (!receiveHeader(response_ptr, Constants::DEFAULT_PING_TIMEOUT_MS * 5)) {
        return "Error: Failed to receive stats response";
    }
    
    if (response_ptr->message_type != static_cast<uint8_t>(Constants::MessageType::STATS_RESPONSE)) {
        return "Error: Unexpected response type";
    }
    
    uint32_t* payload_size_ptr = &(response_ptr->payload_size);
    LOG.debug("SERVER", "Stats response payload size: " + std::to_string(*payload_size_ptr));
    
    if (*payload_size_ptr > 0 && *payload_size_ptr < static_cast<uint32_t>(Constants::FILE_BUFFER_SIZE)) {
        ssize_t received = recv(*socket_ptr_, file_buffer_, *payload_size_ptr, MSG_WAITALL);
        if (received > 0) {
            file_buffer_[received] = '\0';
            LOG.debug("SERVER", "Received stats data: " + std::to_string(received) + " bytes");
            return std::string(file_buffer_);
        }
    }
    
    return "Error: Failed to receive stats data";
}

// ----------------------------------------------------------------------------
// CSV Logging
// ----------------------------------------------------------------------------

bool NetworkMonitor::logBandwidthToCSV(const std::string& filename, const std::string& interface,
                                       double download_bps, double upload_bps) {
    bool file_exists = std::ifstream(filename).good();
    
    std::ofstream csv_file(filename, std::ios::app);
    if (!csv_file.is_open()) {
        LOG.error("CSV", "Could not open file: " + filename);
        return false;
    }
    
    if (!file_exists) {
        csv_file << "Timestamp,Interface,Download_bps,Upload_bps,Download_Mbps,Upload_Mbps\n";
        LOG.debug("CSV", "Created new file with headers: " + filename);
    }
    
    csv_file << getCurrentTimestamp() << ","
             << interface << ","
             << std::fixed << std::setprecision(2)
             << download_bps << ","
             << upload_bps << ","
             << (download_bps / Constants::MEGA) << ","
             << (upload_bps / Constants::MEGA) << "\n";
    
    csv_file.close();
    return true;
}

bool NetworkMonitor::logLatencyToCSV(const std::string& filename, const LatencyResult* result_ptr) {
    bool file_exists = std::ifstream(filename).good();
    
    std::ofstream csv_file(filename, std::ios::app);
    if (!csv_file.is_open()) {
        LOG.error("CSV", "Could not open file: " + filename);
        return false;
    }
    
    if (!file_exists) {
        csv_file << "Timestamp,Host,RTT_ms,Success\n";
    }
    
    csv_file << getCurrentTimestamp() << ","
             << result_ptr->host << ","
             << std::fixed << std::setprecision(2)
             << result_ptr->rtt_ms << ","
             << (result_ptr->success ? "Yes" : "No") << "\n";
    
    csv_file.close();
    LOG.debug("CSV", "Logged latency to " + filename);
    return true;
}

bool NetworkMonitor::logPacketLossToCSV(const std::string& filename, const std::string& host,
                                       const PacketLossStats* stats_ptr) {
    bool file_exists = std::ifstream(filename).good();
    
    std::ofstream csv_file(filename, std::ios::app);
    if (!csv_file.is_open()) {
        LOG.error("CSV", "Could not open file: " + filename);
        return false;
    }
    
    if (!file_exists) {
        csv_file << "Timestamp,Host,Packets_Sent,Packets_Received,Loss_Percentage,"
                 << "Min_RTT_ms,Max_RTT_ms,Avg_RTT_ms,Jitter_ms\n";
    }
    
    csv_file << getCurrentTimestamp() << ","
             << host << ","
             << stats_ptr->packets_sent << ","
             << stats_ptr->packets_received << ","
             << std::fixed << std::setprecision(2)
             << stats_ptr->loss_percentage << ","
             << stats_ptr->min_rtt << ","
             << stats_ptr->max_rtt << ","
             << stats_ptr->avg_rtt << ","
             << stats_ptr->jitter << "\n";
    
    csv_file.close();
    LOG.debug("CSV", "Logged packet loss to " + filename);
    return true;
}

bool NetworkMonitor::logConnectionsToCSV(const std::string& filename, int tcp_total, 
                                         int tcp_established, int udp_total) {
    bool file_exists = std::ifstream(filename).good();
    
    std::ofstream csv_file(filename, std::ios::app);
    if (!csv_file.is_open()) {
        LOG.error("CSV", "Could not open file: " + filename);
        return false;
    }
    
    if (!file_exists) {
        csv_file << "Timestamp,TCP_Total,TCP_Established,UDP_Total,Total_Connections\n";
    }
    
    csv_file << getCurrentTimestamp() << ","
             << tcp_total << ","
             << tcp_established << ","
             << udp_total << ","
             << (tcp_total + udp_total) << "\n";
    
    csv_file.close();
    LOG.debug("CSV", "Logged connections to " + filename);
    return true;
}

bool NetworkMonitor::logFileTransferToCSV(const std::string& filename, const FileTransferResult* result_ptr) {
    bool file_exists = std::ifstream(filename).good();
    
    std::ofstream csv_file(filename, std::ios::app);
    if (!csv_file.is_open()) {
        LOG.error("CSV", "Could not open file: " + filename);
        return false;
    }
    
    if (!file_exists) {
        csv_file << "Timestamp,Filename,Bytes_Sent,Duration_ms,Speed_bps,Success\n";
    }
    
    csv_file << getCurrentTimestamp() << ","
             << result_ptr->filename << ","
             << result_ptr->bytes_sent << ","
             << std::fixed << std::setprecision(2)
             << result_ptr->duration_ms << ","
             << result_ptr->speed_bps << ","
             << (result_ptr->success ? "Yes" : "No") << "\n";
    
    csv_file.close();
    LOG.debug("CSV", "Logged file transfer to " + filename);
    return true;
}

// ============================================================================
// Main Function and CLI
// ============================================================================

void printUsage(const char* program_name) {
    std::cout << "Network Performance Monitor - Client" << std::endl;
    std::cout << std::endl;
    std::cout << "Usage: " << program_name << " [options]" << std::endl;
    std::cout << std::endl;
    std::cout << "Local Monitoring Options:" << std::endl;
    std::cout << "  -l, --list                List available network interfaces" << std::endl;
    std::cout << "  -i, --interface <name>    Monitor specific interface (single reading)" << std::endl;
    std::cout << "  -m, --monitor <name>      Continuously monitor interface" << std::endl;
    std::cout << "  -t, --interval <sec>      Set monitoring interval (default: 1 second)" << std::endl;
    std::cout << "  -c, --connections         Display active network connections" << std::endl;
    std::cout << std::endl;
    std::cout << "ICMP Options (requires root):" << std::endl;
    std::cout << "  -p, --ping <host>         Measure latency to host (ICMP ping)" << std::endl;
    std::cout << "  --timeout <ms>            Set timeout for ping (default: 1000)" << std::endl;
    std::cout << "  --packetloss <host>       Detect packet loss and jitter" << std::endl;
    std::cout << "  --count <num>             Number of packets (default: 10)" << std::endl;
    std::cout << std::endl;
    std::cout << "Server Communication Options:" << std::endl;
    std::cout << "  --connect <host>          Connect to server" << std::endl;
    std::cout << "  --port <port>             Server port (default: " << Constants::DEFAULT_SERVER_PORT << ")" << std::endl;
    std::cout << "  --server-ping             Ping connected server" << std::endl;
    std::cout << "  --send <file>             Send file to server" << std::endl;
    std::cout << "  --server-stats            Get server statistics" << std::endl;
    std::cout << std::endl;
    std::cout << "General Options:" << std::endl;
    std::cout << "  --log <filename>          Log data to CSV file" << std::endl;
    std::cout << "  -v, --verbose             Enable verbose/debug logging" << std::endl;
    std::cout << "  -h, --help                Show this help message" << std::endl;
}

int main(int argc, char* argv[]) {
    // Parse command line arguments using pointers
    std::string mode = "";
    std::string interface = "";
    std::string ping_host = "";
    std::string packetloss_host = "";
    std::string log_file = "";
    std::string server_host = "";
    std::string send_file = "";
    int interval = Constants::DEFAULT_MONITOR_INTERVAL_SEC;
    int timeout_ms = Constants::DEFAULT_PING_TIMEOUT_MS;
    int packet_count = Constants::DEFAULT_PACKET_COUNT;
    int server_port = Constants::DEFAULT_SERVER_PORT;
    bool server_ping = false;
    bool server_stats = false;
    bool verbose = false;
    
    if (argc == 1) {
        printUsage(argv[0]);
        return 0;
    }
    
    for (int i = 1; i < argc; i++) {
        char* arg_ptr = argv[i];
        std::string arg = arg_ptr;
        
        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        }
        else if (arg == "-v" || arg == "--verbose") {
            verbose = true;
        }
        else if (arg == "-l" || arg == "--list") {
            mode = "list";
        }
        else if (arg == "-i" || arg == "--interface") {
            if (i + 1 < argc) {
                mode = "single";
                char* val_ptr = argv[++i];
                interface = val_ptr;
            } else {
                std::cerr << "Error: --interface requires an interface name" << std::endl;
                return 1;
            }
        }
        else if (arg == "-m" || arg == "--monitor") {
            if (i + 1 < argc) {
                mode = "continuous";
                char* val_ptr = argv[++i];
                interface = val_ptr;
            } else {
                std::cerr << "Error: --monitor requires an interface name" << std::endl;
                return 1;
            }
        }
        else if (arg == "-t" || arg == "--interval") {
            if (i + 1 < argc) {
                char* val_ptr = argv[++i];
                interval = std::atoi(val_ptr);
                if (interval <= 0) {
                    std::cerr << "Error: interval must be a positive integer" << std::endl;
                    return 1;
                }
            } else {
                std::cerr << "Error: --interval requires a number" << std::endl;
                return 1;
            }
        }
        else if (arg == "-p" || arg == "--ping") {
            if (i + 1 < argc) {
                mode = "ping";
                char* val_ptr = argv[++i];
                ping_host = val_ptr;
            } else {
                std::cerr << "Error: --ping requires a hostname or IP address" << std::endl;
                return 1;
            }
        }
        else if (arg == "--timeout") {
            if (i + 1 < argc) {
                char* val_ptr = argv[++i];
                timeout_ms = std::atoi(val_ptr);
                if (timeout_ms <= 0) {
                    std::cerr << "Error: timeout must be a positive integer" << std::endl;
                    return 1;
                }
            } else {
                std::cerr << "Error: --timeout requires a number" << std::endl;
                return 1;
            }
        }
        else if (arg == "--packetloss") {
            if (i + 1 < argc) {
                mode = "packetloss";
                char* val_ptr = argv[++i];
                packetloss_host = val_ptr;
            } else {
                std::cerr << "Error: --packetloss requires a hostname or IP address" << std::endl;
                return 1;
            }
        }
        else if (arg == "--count") {
            if (i + 1 < argc) {
                char* val_ptr = argv[++i];
                packet_count = std::atoi(val_ptr);
                if (packet_count <= 0) {
                    std::cerr << "Error: count must be a positive integer" << std::endl;
                    return 1;
                }
            } else {
                std::cerr << "Error: --count requires a number" << std::endl;
                return 1;
            }
        }
        else if (arg == "-c" || arg == "--connections") {
            mode = "connections";
        }
        else if (arg == "--log") {
            if (i + 1 < argc) {
                char* val_ptr = argv[++i];
                log_file = val_ptr;
            } else {
                std::cerr << "Error: --log requires a filename" << std::endl;
                return 1;
            }
        }
        else if (arg == "--connect") {
            if (i + 1 < argc) {
                char* val_ptr = argv[++i];
                server_host = val_ptr;
            } else {
                std::cerr << "Error: --connect requires a hostname" << std::endl;
                return 1;
            }
        }
        else if (arg == "--port") {
            if (i + 1 < argc) {
                char* val_ptr = argv[++i];
                server_port = std::atoi(val_ptr);
                if (server_port <= 0 || server_port > 65535) {
                    std::cerr << "Error: Invalid port number" << std::endl;
                    return 1;
                }
            } else {
                std::cerr << "Error: --port requires a port number" << std::endl;
                return 1;
            }
        }
        else if (arg == "--server-ping") {
            server_ping = true;
        }
        else if (arg == "--send") {
            if (i + 1 < argc) {
                char* val_ptr = argv[++i];
                send_file = val_ptr;
            } else {
                std::cerr << "Error: --send requires a filename" << std::endl;
                return 1;
            }
        }
        else if (arg == "--server-stats") {
            server_stats = true;
        }
        else {
            std::cerr << "Error: Unknown option: " << arg << std::endl;
            printUsage(argv[0]);
            return 1;
        }
    }
    
    // Set up logging
    LOG.setVerbose(verbose);
    
    if (verbose) {
        LOG.info("MAIN", "Verbose mode enabled");
    }
    
    // Create monitor
    NetworkMonitor monitor;
    NetworkMonitor* monitor_ptr = &monitor;
    
    LOG.debug("MAIN", "NetworkMonitor created at " + formatPtr(monitor_ptr));
    
    // Handle server communication modes
    if (!server_host.empty()) {
        if (!monitor_ptr->connectToServer(server_host, server_port)) {
            return 1;
        }
        
        if (server_ping) {
            LatencyResult result = monitor_ptr->pingServerMultiple(packet_count, timeout_ms);
            LatencyResult* result_ptr = &result;
            if (!log_file.empty()) {
                monitor_ptr->logLatencyToCSV(log_file, result_ptr);
                std::cout << "Data logged to: " << log_file << std::endl;
            }
        }
        
        if (!send_file.empty()) {
            FileTransferResult result = monitor_ptr->sendFile(send_file);
            FileTransferResult* result_ptr = &result;
            if (!log_file.empty()) {
                monitor_ptr->logFileTransferToCSV(log_file, result_ptr);
                std::cout << "Data logged to: " << log_file << std::endl;
            }
        }
        
        if (server_stats) {
            std::cout << std::endl << "Server Statistics:" << std::endl;
            std::cout << "==================" << std::endl;
            std::cout << monitor_ptr->getServerStats() << std::endl;
        }
        
        monitor_ptr->disconnectFromServer();
        return 0;
    }
    
    // Handle local monitoring modes
    if (mode == "list") {
        std::cout << "Available network interfaces:" << std::endl;
        auto interfaces = monitor_ptr->getAvailableInterfaces();
        if (interfaces.empty()) {
            std::cout << "  No interfaces found (excluding loopback)" << std::endl;
        } else {
            for (size_t i = 0; i < interfaces.size(); i++) {
                const std::string* iface_ptr = &interfaces[i];
                std::cout << "  - " << *iface_ptr << std::endl;
            }
        }
    }
    else if (mode == "single") {
        std::cout << "Measuring bandwidth for interface: " << interface << std::endl;
        std::cout << "Please wait..." << std::endl << std::endl;
        monitor_ptr->displayBandwidth(interface);
        
        if (!log_file.empty()) {
            double download_bps, upload_bps;
            double* download_ptr = &download_bps;
            double* upload_ptr = &upload_bps;
            if (monitor_ptr->getBandwidth(interface, download_ptr, upload_ptr)) {
                monitor_ptr->logBandwidthToCSV(log_file, interface, *download_ptr, *upload_ptr);
                std::cout << "Data logged to: " << log_file << std::endl;
            }
        }
    }
    else if (mode == "continuous") {
        monitor_ptr->monitorBandwidthContinuous(interface, interval, log_file);
    }
    else if (mode == "ping") {
        std::cout << "Pinging " << ping_host << "..." << std::endl;
        LatencyResult result = monitor_ptr->measureLatency(ping_host, timeout_ms);
        LatencyResult* result_ptr = &result;
        
        if (result_ptr->success) {
            std::cout << "Reply from " << result_ptr->host << ": time=" 
                      << std::fixed << std::setprecision(2) << result_ptr->rtt_ms 
                      << " ms" << std::endl;
            
            if (!log_file.empty()) {
                monitor_ptr->logLatencyToCSV(log_file, result_ptr);
                std::cout << "Data logged to: " << log_file << std::endl;
            }
        } else {
            std::cout << "Request timed out or failed." << std::endl;
            if (!log_file.empty()) {
                monitor_ptr->logLatencyToCSV(log_file, result_ptr);
            }
            return 1;
        }
    }
    else if (mode == "packetloss") {
        PacketLossStats stats = monitor_ptr->detectPacketLoss(packetloss_host, packet_count);
        PacketLossStats* stats_ptr = &stats;
        
        std::cout << std::endl << "Packet Loss Statistics:" << std::endl;
        std::cout << "=========================" << std::endl;
        std::cout << std::fixed << std::setprecision(2);
        std::cout << "Packets sent:     " << stats_ptr->packets_sent << std::endl;
        std::cout << "Packets received: " << stats_ptr->packets_received << std::endl;
        std::cout << "Packet loss:      " << stats_ptr->loss_percentage << "%" << std::endl;
        
        if (stats_ptr->packets_received > 0) {
            std::cout << "Min RTT:          " << stats_ptr->min_rtt << " ms" << std::endl;
            std::cout << "Max RTT:          " << stats_ptr->max_rtt << " ms" << std::endl;
            std::cout << "Avg RTT:          " << stats_ptr->avg_rtt << " ms" << std::endl;
            std::cout << "Jitter:           " << stats_ptr->jitter << " ms" << std::endl;
        }
        
        if (!log_file.empty()) {
            monitor_ptr->logPacketLossToCSV(log_file, packetloss_host, stats_ptr);
            std::cout << "Data logged to: " << log_file << std::endl;
        }
    }
    else if (mode == "connections") {
        monitor_ptr->displayActiveConnections();
        
        if (!log_file.empty()) {
            int tcp_total, tcp_established, udp_total;
            int* tcp_total_ptr = &tcp_total;
            int* tcp_established_ptr = &tcp_established;
            int* udp_total_ptr = &udp_total;
            
            if (monitor_ptr->getConnectionStats(tcp_total_ptr, tcp_established_ptr, udp_total_ptr)) {
                monitor_ptr->logConnectionsToCSV(log_file, *tcp_total_ptr, *tcp_established_ptr, *udp_total_ptr);
                std::cout << "Data logged to: " << log_file << std::endl;
            }
        }
    }
    else if (mode.empty() && server_host.empty()) {
        std::cerr << "Error: No valid mode specified" << std::endl;
        printUsage(argv[0]);
        return 1;
    }
    
    return 0;
}
