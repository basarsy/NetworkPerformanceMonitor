// Network Performance Monitor - Server Component
// TCP server that receives files and displays network statistics
//
// Compile: g++ -std=c++11 -o netserver network_server.cpp -pthread
// Run: ./netserver [--port PORT] [--verbose]

#include <iostream>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <thread>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>
#include <sys/time.h>
#include <chrono>
#include <string>
#include <vector>
#include <cstdlib>
#include <csignal>
#include <atomic>
#include <mutex>
#include <cmath>
#include <random>

// ============================================================================
// Constants
// ============================================================================

namespace Constants {
    // Network constants
    constexpr int DEFAULT_PORT = 8888;
    constexpr int MAX_PENDING_CONNECTIONS = 5;
    constexpr int BUFFER_SIZE = 4096;
    constexpr int HEADER_SIZE = 256;
    
    // Timeout constants
    constexpr int SOCKET_TIMEOUT_SEC = 30;
    
    // Protocol constants
    constexpr char PROTOCOL_VERSION = 1;
    constexpr uint32_t MAGIC_NUMBER = 0x4E504D31;  // "NPM1"
    
    // =========================================================================
    // CHANNEL SIMULATION PARAMETERS
    // =========================================================================
    // 
    // ┌─────────────────────────────────────────────────────────────────────┐
    // │  MODE SELECTION - Change this to switch between modes:              │
    // │                                                                     │
    // │  AUTO_DETECT_NETWORK = true   → Uses REAL WiFi SNR from system     │
    // │  AUTO_DETECT_NETWORK = false  → Uses SIMULATED values below        │
    // └─────────────────────────────────────────────────────────────────────┘
    //
    constexpr bool AUTO_DETECT_NETWORK = false;  // <-- CHANGE THIS
    
    // ┌─────────────────────────────────────────────────────────────────────┐
    // │  SIMULATION VALUES (only used when AUTO_DETECT_NETWORK = false)     │
    // └─────────────────────────────────────────────────────────────────────┘
    //
    // SNR (Signal-to-Noise Ratio) in decibels (dB)
    // Higher SNR = cleaner signal = fewer bit errors
    // Typical values: 0-10 dB (poor), 10-20 dB (good), 20-40 dB (excellent)
    constexpr double SNR_DB = 20.0;              // <-- CHANGE THIS FOR SIMULATION
    
    // Bandwidth in Hz (bits per second capacity of channel)
    // Examples: 1000000 = 1 MHz, 10000000 = 10 MHz
    constexpr double BANDWIDTH_HZ = 1000000.0;   // <-- CHANGE THIS FOR SIMULATION
    
    // Enable/disable bit error simulation (simulates noisy channel)
    constexpr bool SIMULATE_BIT_ERRORS = true;   // <-- CHANGE THIS
    // 
    // =========================================================================
    
    // Message types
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
// Channel Simulation (Communication Theory)
// ============================================================================

// Structure to hold WiFi signal info read from system
struct WiFiSignalInfo {
    std::string interface_name;
    double signal_level_dbm;    // Signal strength in dBm
    double noise_level_dbm;     // Noise floor in dBm
    double snr_db;              // Calculated SNR in dB
    double link_quality;        // Link quality percentage
    bool valid;                 // Whether reading was successful
    
    WiFiSignalInfo() : signal_level_dbm(0), noise_level_dbm(0), 
                       snr_db(0), link_quality(0), valid(false) {}
};

class ChannelSimulation {
public:
    // Singleton instance
    static ChannelSimulation& getInstance() {
        static ChannelSimulation instance;
        return instance;
    }
    
    // Read WiFi signal info from /proc/net/wireless
    WiFiSignalInfo readWiFiSignal() {
        WiFiSignalInfo info;
        
        std::ifstream wireless_file("/proc/net/wireless");
        if (!wireless_file.is_open()) {
            return info;  // Not available (maybe using Ethernet)
        }
        
        std::string line;
        // Skip first two header lines
        std::getline(wireless_file, line);
        std::getline(wireless_file, line);
        
        // Read interface data
        if (std::getline(wireless_file, line)) {
            // Format: "iface: status link level noise nwid crypt frag retry misc"
            // Example: "wlan0: 0000   70.  -40.  -95.   0   0   0   0   0"
            
            std::istringstream iss(line);
            std::string iface;
            int status;
            double link, level, noise;
            
            // Parse interface name (remove colon)
            iss >> iface;
            if (!iface.empty() && iface.back() == ':') {
                iface.pop_back();
            }
            
            // Parse values
            iss >> status >> link >> level >> noise;
            
            info.interface_name = iface;
            info.link_quality = link;
            info.signal_level_dbm = level;
            info.noise_level_dbm = noise;
            info.snr_db = level - noise;  // SNR = Signal - Noise (in dB)
            info.valid = true;
        }
        
        wireless_file.close();
        return info;
    }
    
    // Get current SNR in dB (auto-detect or simulated)
    double getSNRdB() const {
        if (Constants::AUTO_DETECT_NETWORK && wifi_info_.valid) {
            return wifi_info_.snr_db;
        }
        return Constants::SNR_DB;
    }
    
    // Get current bandwidth in Hz (auto-detect measures actual, simulated uses constant)
    double getBandwidthHz() const {
        if (Constants::AUTO_DETECT_NETWORK && measured_bandwidth_hz_ > 0) {
            return measured_bandwidth_hz_;
        }
        return Constants::BANDWIDTH_HZ;
    }
    
    // Get SNR in linear scale (not dB)
    double getSNRLinear() const {
        // SNR_linear = 10^(SNR_dB / 10)
        return std::pow(10.0, getSNRdB() / 10.0);
    }
    
    // Calculate Shannon Capacity: C = B * log2(1 + SNR)
    // Returns theoretical maximum bits per second
    double getShannonCapacity() const {
        double snr_linear = getSNRLinear();
        double capacity_bps = getBandwidthHz() * std::log2(1.0 + snr_linear);
        return capacity_bps;
    }
    
    // Calculate theoretical BER (Bit Error Rate) based on SNR
    // Using BPSK approximation: BER ≈ 0.5 * erfc(sqrt(SNR))
    // For simplicity, we use: BER ≈ 0.5 * exp(-SNR_linear)
    double getTheoreticalBER() const {
        double snr_linear = getSNRLinear();
        // Simplified BER model for demonstration
        // Real BER depends on modulation scheme
        double ber = 0.5 * std::exp(-snr_linear);
        return ber;
    }
    
    // Simulate bit errors on a data buffer
    // Returns number of bits that were flipped
    // Note: In AUTO_DETECT mode with real network, TCP ensures no bit errors at app layer
    uint64_t simulateBitErrors(char* data, size_t size) {
        // In auto-detect mode, don't simulate errors (TCP handles this)
        if (Constants::AUTO_DETECT_NETWORK) {
            return 0;  // Real network - TCP guarantees no bit errors at app layer
        }
        
        if (!Constants::SIMULATE_BIT_ERRORS) {
            return 0;
        }
        
        double ber = getTheoreticalBER();
        uint64_t bits_flipped = 0;
        
        // Use random number generator
        std::uniform_real_distribution<double> dist(0.0, 1.0);
        
        // Check each bit for error
        for (size_t byte_idx = 0; byte_idx < size; byte_idx++) {
            for (int bit_idx = 0; bit_idx < 8; bit_idx++) {
                if (dist(rng_) < ber) {
                    // Flip this bit
                    data[byte_idx] ^= (1 << bit_idx);
                    bits_flipped++;
                }
            }
        }
        
        return bits_flipped;
    }
    
    // Track statistics
    void addTransferStats(uint64_t bytes, uint64_t bits_flipped, double duration_sec) {
        total_bytes_transferred_ += bytes;
        total_bits_transferred_ += bytes * 8;
        total_bits_flipped_ += bits_flipped;
        total_transfer_time_ += duration_sec;
        
        // Update measured bandwidth based on actual throughput
        if (duration_sec > 0) {
            measured_bandwidth_hz_ = (bytes * 8.0) / duration_sec;
        }
    }
    
    // Get actual throughput in bits per second
    double getActualThroughput() const {
        if (total_transfer_time_ <= 0) return 0;
        return (total_bits_transferred_ / total_transfer_time_);
    }
    
    // Get measured BER from actual transfers
    double getMeasuredBER() const {
        if (total_bits_transferred_ == 0) return 0;
        return static_cast<double>(total_bits_flipped_) / total_bits_transferred_;
    }
    
    // Get total bits flipped
    uint64_t getTotalBitsFlipped() const { return total_bits_flipped_; }
    
    // Get total bits transferred
    uint64_t getTotalBitsTransferred() const { return total_bits_transferred_; }
    
    // Get efficiency: actual throughput / Shannon capacity
    double getEfficiency() const {
        double shannon = getShannonCapacity();
        double actual = getActualThroughput();
        if (shannon <= 0) return 0;
        return (actual / shannon) * 100.0;
    }
    
    // Reset statistics
    void reset() {
        total_bytes_transferred_ = 0;
        total_bits_transferred_ = 0;
        total_bits_flipped_ = 0;
        total_transfer_time_ = 0;
        measured_bandwidth_hz_ = 0;
    }
    
    // Initialize - read WiFi info if in auto mode
    void initialize() {
        if (Constants::AUTO_DETECT_NETWORK) {
            wifi_info_ = readWiFiSignal();
        }
    }
    
    // Get WiFi info
    const WiFiSignalInfo& getWiFiInfo() const { return wifi_info_; }
    
    // Check if using auto-detect mode
    bool isAutoDetect() const { return Constants::AUTO_DETECT_NETWORK; }
    
    // Print simulation parameters
    void printParameters() {
        if (Constants::AUTO_DETECT_NETWORK) {
            // Re-read WiFi info for current values
            wifi_info_ = readWiFiSignal();
            
            std::cout << "┌─ CHANNEL: AUTO-DETECT MODE (Real Network) ─────────────┐" << std::endl;
            
            if (wifi_info_.valid) {
                std::cout << "│  Interface:        " << wifi_info_.interface_name << std::endl;
                std::cout << "│  Signal Level:     " << std::fixed << std::setprecision(1) 
                          << wifi_info_.signal_level_dbm << " dBm" << std::endl;
                std::cout << "│  Noise Level:      " << std::fixed << std::setprecision(1) 
                          << wifi_info_.noise_level_dbm << " dBm" << std::endl;
                std::cout << "│  SNR (calculated): " << std::fixed << std::setprecision(1) 
                          << wifi_info_.snr_db << " dB" << std::endl;
                std::cout << "│  Link Quality:     " << std::fixed << std::setprecision(0) 
                          << wifi_info_.link_quality << " %" << std::endl;
            } else {
                std::cout << "│  WiFi:             Not detected (Ethernet?)" << std::endl;
                std::cout << "│  Note:             Using measured throughput only" << std::endl;
            }
            std::cout << "│  Bandwidth:        Will be measured during transfer" << std::endl;
            std::cout << "│  Bit Errors:       DISABLED (TCP guarantees delivery)" << std::endl;
            std::cout << "└──────────────────────────────────────────────────────────┘" << std::endl;
        } else {
            std::cout << "┌─ CHANNEL: SIMULATION MODE ──────────────────────────────┐" << std::endl;
            std::cout << "│  SNR:              " << std::fixed << std::setprecision(1) 
                      << Constants::SNR_DB << " dB (hardcoded)" << std::endl;
            std::cout << "│  Bandwidth:        " << std::fixed << std::setprecision(2)
                      << (Constants::BANDWIDTH_HZ / 1000000.0) << " MHz (hardcoded)" << std::endl;
            std::cout << "│  Shannon Capacity: " << std::fixed << std::setprecision(2) 
                      << (getShannonCapacity() / 1000000.0) << " Mbps (theoretical max)" << std::endl;
            std::cout << "│  Theoretical BER:  " << std::scientific << std::setprecision(2) 
                      << getTheoreticalBER() << std::endl;
            std::cout << "│  Bit Errors:       " << (Constants::SIMULATE_BIT_ERRORS ? "ENABLED" : "DISABLED") << std::endl;
            std::cout << "└──────────────────────────────────────────────────────────┘" << std::endl;
        }
    }

private:
    ChannelSimulation() 
        : total_bytes_transferred_(0)
        , total_bits_transferred_(0)
        , total_bits_flipped_(0)
        , total_transfer_time_(0)
        , measured_bandwidth_hz_(0)
        , rng_(std::random_device{}()) {
        // Initialize WiFi info on construction
        if (Constants::AUTO_DETECT_NETWORK) {
            wifi_info_ = readWiFiSignal();
        }
    }
    
    uint64_t total_bytes_transferred_;
    uint64_t total_bits_transferred_;
    uint64_t total_bits_flipped_;
    double total_transfer_time_;
    double measured_bandwidth_hz_;
    std::mt19937 rng_;
    WiFiSignalInfo wifi_info_;
};

// Global channel simulation reference
#define CHANNEL ChannelSimulation::getInstance()

// ============================================================================
// Protocol Header Structure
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
// Server Statistics
// ============================================================================

struct ServerStats {
    std::atomic<uint64_t> total_bytes_received{0};
    std::atomic<uint64_t> total_packets_received{0};
    std::atomic<uint64_t> total_connections{0};
    std::atomic<uint64_t> active_connections{0};
    std::atomic<uint64_t> files_received{0};
    std::chrono::steady_clock::time_point start_time;
    
    ServerStats() : start_time(std::chrono::steady_clock::now()) {}
};

// ============================================================================
// Global State
// ============================================================================

std::atomic<bool> g_running{true};
ServerStats g_stats;

// ============================================================================
// Utility Functions
// ============================================================================

uint64_t getCurrentTimestampMs() {
    auto now = std::chrono::system_clock::now();
    auto duration = now.time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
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

std::string formatDuration(double seconds) {
    std::ostringstream oss;
    if (seconds >= 3600) {
        int hours = static_cast<int>(seconds / 3600);
        int mins = static_cast<int>((seconds - hours * 3600) / 60);
        oss << hours << "h " << mins << "m";
    } else if (seconds >= 60) {
        int mins = static_cast<int>(seconds / 60);
        int secs = static_cast<int>(seconds) % 60;
        oss << mins << "m " << secs << "s";
    } else {
        oss << std::fixed << std::setprecision(1) << seconds << "s";
    }
    return oss.str();
}

// Progress bar helper - prints progress at 25%, 50%, 75%, 100% milestones
// Returns true if this is a new milestone that should be printed
int g_last_milestone = -1;

void printProgressBar(uint64_t current, uint64_t total, double speed) {
    double progress = (total > 0) ? (static_cast<double>(current) / total) : 0;
    if (progress > 1.0) progress = 1.0;
    
    int percent = static_cast<int>(progress * 100);
    int milestone = percent / 25;  // 0, 1, 2, 3, 4 (for 0%, 25%, 50%, 75%, 100%)
    
    // Only print at new milestones
    if (milestone > g_last_milestone) {
        g_last_milestone = milestone;
        
        const int BAR_WIDTH = 20;
        int filled = static_cast<int>(progress * BAR_WIDTH);
        
        std::cout << "  │  ";
        for (int i = 0; i < BAR_WIDTH; i++) {
            if (i < filled) std::cout << "█";
            else std::cout << "░";
        }
        std::cout << "  " << std::setw(3) << percent << "% | " 
                  << formatBytes(current) << " | "
                  << formatBytes(static_cast<uint64_t>(speed)) << "/s" << std::endl;
    }
}

// Format pointer address for logging
std::string formatPtr(const void* ptr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << reinterpret_cast<uintptr_t>(ptr);
    return oss.str();
}

// ============================================================================
// Signal Handler
// ============================================================================

void signalHandler(int signum) {
    if (signum == SIGINT || signum == SIGTERM) {
        LOG.info("SIGNAL", "Shutdown signal received (signal=" + std::to_string(signum) + ")");
        g_running = false;
    }
}

// ============================================================================
// Client Handler
// ============================================================================

class ClientHandler {
public:
    ClientHandler(int client_socket, const std::string& client_addr, int client_port)
        : client_socket_(client_socket)
        , client_addr_(client_addr)
        , client_port_(client_port)
        , bytes_received_(0)
        , packets_received_(0)
        , buffer_(nullptr)
        , current_file_size_(0)
        , expected_file_size_(0)
        , last_bytes_for_speed_(0)
        , current_speed_(0)
        , file_bits_flipped_(0)
        , file_bits_total_(0) {
        
        connection_start_ = std::chrono::steady_clock::now();
        last_speed_calc_ = connection_start_;
        
        // Allocate buffer using pointer
        buffer_ = new char[Constants::BUFFER_SIZE];
        LOG.debug("MEMORY", "Allocated buffer at " + formatPtr(buffer_) + 
                  " size=" + std::to_string(Constants::BUFFER_SIZE));
    }
    
    ~ClientHandler() {
        // Free buffer
        if (buffer_ != nullptr) {
            LOG.debug("MEMORY", "Freeing buffer at " + formatPtr(buffer_));
            delete[] buffer_;
            buffer_ = nullptr;
        }
        
        // Close socket
        if (client_socket_ >= 0) {
            LOG.debug("SOCKET", "Closing socket fd=" + std::to_string(client_socket_));
            close(client_socket_);
            client_socket_ = -1;
        }
    }
    
    void handle() {
        // Print session start separator
        std::cout << std::endl;
        std::cout << "────────────────────────────────────────────────────────────" << std::endl;
        LOG.info("CONN", ">>> NEW CONNECTION from " + client_addr_ + ":" + std::to_string(client_port_));
        std::cout << "────────────────────────────────────────────────────────────" << std::endl;
        
        g_stats.active_connections++;
        
        // Set socket timeout using pointer to socket
        struct timeval tv;
        tv.tv_sec = Constants::SOCKET_TIMEOUT_SEC;
        tv.tv_usec = 0;
        setsockopt(client_socket_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        
        while (g_running) {
            // Receive header using pointer
            ProtocolHeader header;
            ProtocolHeader* header_ptr = &header;
            
            LOG.debug("RECV", "Waiting for header at " + formatPtr(header_ptr));
            
            ssize_t header_received = recv(client_socket_, header_ptr, sizeof(ProtocolHeader), MSG_WAITALL);
            
            if (header_received <= 0) {
                if (header_received == 0) {
                    LOG.info("CONN", "Client disconnected: " + client_addr_);
                } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    LOG.error("RECV", "Receive error: " + std::string(strerror(errno)));
                }
                break;
            }
            
            // Validate magic number using pointer access
            uint32_t* magic_ptr = &(header_ptr->magic);
            LOG.debug("PROTO", "Received magic=0x" + toHex(*magic_ptr) + 
                      " expected=0x" + toHex(Constants::MAGIC_NUMBER));
            
            if (*magic_ptr != Constants::MAGIC_NUMBER) {
                LOG.warn("PROTO", "Invalid magic number from " + client_addr_);
                sendError("Invalid protocol magic number");
                continue;
            }
            
            bytes_received_ += header_received;
            packets_received_++;
            g_stats.total_bytes_received += header_received;
            g_stats.total_packets_received++;
            
            LOG.debug("STAT", "Bytes received: " + std::to_string(bytes_received_) + 
                      " packets: " + std::to_string(packets_received_));
            
            // Handle message using pointer to header
            handleMessage(header_ptr);
        }
        
        // Print session summary with separator
        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - connection_start_).count() / 1000.0;
        
        std::cout << "- - - - - - - - - - - - - - - - - - - - - - - - - - - - - - " << std::endl;
        LOG.info("CONN", "<<< CONNECTION CLOSED: " + client_addr_);
        
        std::ostringstream summary;
        summary << "Session Summary: "
                << "Duration=" << formatDuration(duration) << ", "
                << "Received=" << formatBytes(bytes_received_) << ", "
                << "Packets=" << packets_received_;
        LOG.info("STAT", summary.str());
        std::cout << "────────────────────────────────────────────────────────────" << std::endl;
        std::cout << std::endl;
        
        g_stats.active_connections--;
    }

private:
    std::string toHex(uint32_t value) {
        std::ostringstream oss;
        oss << std::hex << std::uppercase << value;
        return oss.str();
    }
    
    void handleMessage(ProtocolHeader* header_ptr) {
        Constants::MessageType msg_type = static_cast<Constants::MessageType>(header_ptr->message_type);
        
        LOG.debug("PROTO", "Message type=0x" + toHex(header_ptr->message_type) + 
                  " payload_size=" + std::to_string(header_ptr->payload_size) +
                  " seq=" + std::to_string(header_ptr->sequence_number));
        
        switch (msg_type) {
            case Constants::MessageType::PING_REQUEST:
                handlePing(header_ptr);
                break;
                
            case Constants::MessageType::FILE_TRANSFER_START:
                handleFileTransferStart(header_ptr);
                break;
                
            case Constants::MessageType::FILE_TRANSFER_DATA:
                handleFileTransferData(header_ptr);
                break;
                
            case Constants::MessageType::FILE_TRANSFER_END:
                handleFileTransferEnd(header_ptr);
                break;
                
            case Constants::MessageType::STATS_REQUEST:
                handleStatsRequest(header_ptr);
                break;
                
            default:
                LOG.warn("PROTO", "Unknown message type: 0x" + toHex(header_ptr->message_type));
                break;
        }
    }
    
    void handlePing(ProtocolHeader* request_ptr) {
        LOG.info("PING", "◄── Ping #" + std::to_string(request_ptr->sequence_number) + 
                 " from " + client_addr_ + " ──► Pong sent");
        
        // Build response using pointer
        ProtocolHeader response;
        ProtocolHeader* response_ptr = &response;
        
        response_ptr->magic = Constants::MAGIC_NUMBER;
        response_ptr->version = Constants::PROTOCOL_VERSION;
        response_ptr->message_type = static_cast<uint8_t>(Constants::MessageType::PING_RESPONSE);
        response_ptr->payload_size = 0;
        response_ptr->sequence_number = request_ptr->sequence_number;
        response_ptr->timestamp = getCurrentTimestampMs();
        
        LOG.debug("SEND", "Sending ping response to " + formatPtr(response_ptr));
        send(client_socket_, response_ptr, sizeof(ProtocolHeader), 0);
    }
    
    void handleFileTransferStart(ProtocolHeader* header_ptr) {
        uint32_t payload_size = header_ptr->payload_size;
        
        // Payload format: [8 bytes file_size][filename...]
        if (payload_size > sizeof(uint64_t) && payload_size < Constants::BUFFER_SIZE) {
            // Receive entire payload into buffer
            char* recv_ptr = buffer_;
            ssize_t received = recv(client_socket_, recv_ptr, payload_size, MSG_WAITALL);
            
            if (received > static_cast<ssize_t>(sizeof(uint64_t))) {
                // Parse file size from first 8 bytes
                uint64_t* size_ptr = reinterpret_cast<uint64_t*>(recv_ptr);
                expected_file_size_ = *size_ptr;
                
                // Parse filename from remaining bytes
                char* filename_ptr = recv_ptr + sizeof(uint64_t);
                size_t filename_len = received - sizeof(uint64_t);
                current_filename_ = std::string(filename_ptr, filename_len);
                
                // Print file transfer header
                std::cout << "  ┌─ RECEIVING FILE ───────────────────────────────────────┐" << std::endl;
                std::cout << "  │  From:     " << client_addr_ << std::endl;
                std::cout << "  │  Filename: " << current_filename_ << std::endl;
                std::cout << "  │  Size:     " << formatBytes(expected_file_size_) << std::endl;
                std::cout << "  ├──────────────────────────────────────────────────────────┤" << std::endl;
                
                LOG.debug("FILE", "Expected size: " + std::to_string(expected_file_size_) + 
                          " filename: " + current_filename_);
                
                // Create received files directory
                system("mkdir -p received_files");
                
                // Open file for writing
                std::string filepath = "received_files/" + current_filename_;
                current_file_.open(filepath, std::ios::binary);
                
                if (current_file_.is_open()) {
                    current_file_size_ = 0;
                    last_bytes_for_speed_ = 0;
                    current_speed_ = 0;
                    g_last_milestone = -1;  // Reset progress milestones
                    file_transfer_start_ = std::chrono::steady_clock::now();
                    last_speed_calc_ = file_transfer_start_;
                    
                    // Reset channel simulation stats for this file
                    file_bits_flipped_ = 0;
                    file_bits_total_ = 0;
                    
                    LOG.debug("FILE", "Opened file for writing: " + filepath);
                    sendAck(header_ptr->sequence_number);
                } else {
                    LOG.error("FILE", "Failed to create file: " + filepath);
                    sendError("Failed to create file");
                }
                
                bytes_received_ += received;
                g_stats.total_bytes_received += received;
            }
        }
    }
    
    void handleFileTransferData(ProtocolHeader* header_ptr) {
        if (!current_file_.is_open()) {
            LOG.error("FILE", "No file transfer in progress");
            sendError("No file transfer in progress");
            return;
        }
        
        uint32_t remaining = header_ptr->payload_size;
        LOG.debug("FILE", "Receiving data chunk: " + std::to_string(remaining) + " bytes");
        
        // Receive file data using pointer arithmetic
        char* write_ptr = buffer_;
        
        while (remaining > 0 && g_running) {
            uint32_t to_read = std::min(remaining, static_cast<uint32_t>(Constants::BUFFER_SIZE));
            
            ssize_t received = recv(client_socket_, write_ptr, to_read, MSG_WAITALL);
            
            if (received <= 0) {
                LOG.error("FILE", "File transfer interrupted");
                break;
            }
            
            // Apply channel simulation - simulate bit errors on received data
            uint64_t bits_in_chunk = received * 8;
            uint64_t bits_flipped = CHANNEL.simulateBitErrors(write_ptr, received);
            file_bits_total_ += bits_in_chunk;
            file_bits_flipped_ += bits_flipped;
            
            // Write to file using pointer (with simulated errors applied)
            current_file_.write(write_ptr, received);
            current_file_size_ += received;
            remaining -= received;
            
            bytes_received_ += received;
            g_stats.total_bytes_received += received;
        }
        
        // Calculate speed
        auto now = std::chrono::steady_clock::now();
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - last_speed_calc_).count();
        
        if (elapsed_ms >= 100) {  // Update speed every 100ms
            uint64_t bytes_delta = current_file_size_ - last_bytes_for_speed_;
            current_speed_ = (bytes_delta * 1000.0) / elapsed_ms;
            last_bytes_for_speed_ = current_file_size_;
            last_speed_calc_ = now;
        }
        
        // Show progress bar (single line, updates in place)
        printProgressBar(current_file_size_, expected_file_size_, current_speed_);
        
        packets_received_++;
        g_stats.total_packets_received++;
        
        sendAck(header_ptr->sequence_number);
    }
    
    void handleFileTransferEnd(ProtocolHeader* header_ptr) {
        if (current_file_.is_open()) {
            current_file_.close();
            
            auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - file_transfer_start_).count();
            
            double duration_sec = duration / 1000.0;
            double speed = (duration > 0) ? (current_file_size_ * 1000.0 / duration) : 0;
            double actual_bps = (duration_sec > 0) ? (file_bits_total_ / duration_sec) : 0;
            double shannon_bps = CHANNEL.getShannonCapacity();
            double efficiency = (shannon_bps > 0) ? (actual_bps / shannon_bps) * 100.0 : 0;
            double measured_ber = (file_bits_total_ > 0) ? 
                static_cast<double>(file_bits_flipped_) / file_bits_total_ : 0;
            
            // Update global channel stats
            CHANNEL.addTransferStats(current_file_size_, file_bits_flipped_, duration_sec);
            
            // Print completion line
            std::cout << "  │  ████████████████████  100% | COMPLETE!" << std::endl;
            std::cout << "  ├──────────────────────────────────────────────────────────┤" << std::endl;
            std::cout << "  │  ✓ Transfer Complete                                     │" << std::endl;
            std::cout << "  │  Duration: " << std::setw(8) << duration << " ms                                │" << std::endl;
            std::cout << "  │  Avg Speed: " << std::setw(10) << formatBytes(static_cast<uint64_t>(speed)) << "/s                          │" << std::endl;
            std::cout << "  │  Saved to: received_files/" << current_filename_ << std::endl;
            std::cout << "  ├──────────────────────────────────────────────────────────┤" << std::endl;
            if (CHANNEL.isAutoDetect()) {
                std::cout << "  │  CHANNEL: AUTO-DETECT (Real Network)                     │" << std::endl;
            } else {
                std::cout << "  │  CHANNEL: SIMULATION MODE                                │" << std::endl;
            }
            std::cout << "  ├──────────────────────────────────────────────────────────┤" << std::endl;
            std::cout << "  │  SNR:              " << std::fixed << std::setprecision(1) 
                      << std::setw(8) << CHANNEL.getSNRdB() << " dB                           │" << std::endl;
            std::cout << "  │  Bandwidth:        " << std::fixed << std::setprecision(2) 
                      << std::setw(8) << (CHANNEL.getBandwidthHz() / 1000000.0) << " MHz                          │" << std::endl;
            std::cout << "  │  Shannon Capacity: " << std::fixed << std::setprecision(2) 
                      << std::setw(8) << (shannon_bps / 1000000.0) << " Mbps                         │" << std::endl;
            std::cout << "  │  Actual Throughput:" << std::fixed << std::setprecision(2) 
                      << std::setw(8) << (actual_bps / 1000000.0) << " Mbps                         │" << std::endl;
            std::cout << "  │  Efficiency:       " << std::fixed << std::setprecision(4) 
                      << std::setw(8) << efficiency << " %                            │" << std::endl;
            std::cout << "  ├──────────────────────────────────────────────────────────┤" << std::endl;
            std::cout << "  │  Total Bits:       " << std::setw(12) << file_bits_total_ << "                      │" << std::endl;
            std::cout << "  │  Bits Flipped:     " << std::setw(12) << file_bits_flipped_ << "                      │" << std::endl;
            std::cout << "  │  Theoretical BER:  " << std::scientific << std::setprecision(2) 
                      << std::setw(12) << CHANNEL.getTheoreticalBER() << "                      │" << std::endl;
            std::cout << "  │  Measured BER:     " << std::scientific << std::setprecision(2) 
                      << std::setw(12) << measured_ber << "                      │" << std::endl;
            std::cout << "  └──────────────────────────────────────────────────────────┘" << std::endl;
            
            LOG.info("FILE", "✓ File saved: received_files/" + current_filename_);
            
            std::ostringstream sim_log;
            sim_log << "Channel: SNR=" << CHANNEL.getSNRdB() << "dB, "
                    << "BER=" << std::scientific << measured_ber << ", "
                    << "Bits=" << file_bits_total_ << ", "
                    << "Flipped=" << file_bits_flipped_;
            LOG.info("SIM", sim_log.str());
            
            g_stats.files_received++;
            
            sendAck(header_ptr->sequence_number);
        }
        
        current_filename_.clear();
        current_file_size_ = 0;
        expected_file_size_ = 0;
        file_bits_flipped_ = 0;
        file_bits_total_ = 0;
    }
    
    void handleStatsRequest(ProtocolHeader* header_ptr) {
        LOG.info("STAT", "Stats request from " + client_addr_);
        
        // Build stats response
        std::ostringstream stats;
        auto uptime = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - g_stats.start_time).count();
        
        // Use pointers to atomic values
        uint64_t* total_conn_ptr = reinterpret_cast<uint64_t*>(&g_stats.total_connections);
        uint64_t* active_conn_ptr = reinterpret_cast<uint64_t*>(&g_stats.active_connections);
        uint64_t* bytes_ptr = reinterpret_cast<uint64_t*>(&g_stats.total_bytes_received);
        uint64_t* packets_ptr = reinterpret_cast<uint64_t*>(&g_stats.total_packets_received);
        uint64_t* files_ptr = reinterpret_cast<uint64_t*>(&g_stats.files_received);
        
        stats << "Server Uptime: " << formatDuration(static_cast<double>(uptime)) << "\n"
              << "Total Connections: " << g_stats.total_connections.load() << "\n"
              << "Active Connections: " << g_stats.active_connections.load() << "\n"
              << "Total Bytes Received: " << formatBytes(g_stats.total_bytes_received.load()) << "\n"
              << "Total Packets: " << g_stats.total_packets_received.load() << "\n"
              << "Files Received: " << g_stats.files_received.load();
        
        LOG.debug("STAT", "Stats pointers: total_conn=" + formatPtr(total_conn_ptr) +
                  " active=" + formatPtr(active_conn_ptr) + " bytes=" + formatPtr(bytes_ptr));
        
        std::string stats_str = stats.str();
        
        // Send response using pointers
        ProtocolHeader response;
        ProtocolHeader* response_ptr = &response;
        
        response_ptr->magic = Constants::MAGIC_NUMBER;
        response_ptr->version = Constants::PROTOCOL_VERSION;
        response_ptr->message_type = static_cast<uint8_t>(Constants::MessageType::STATS_RESPONSE);
        response_ptr->payload_size = stats_str.size();
        response_ptr->sequence_number = header_ptr->sequence_number;
        response_ptr->timestamp = getCurrentTimestampMs();
        
        const char* data_ptr = stats_str.c_str();
        
        LOG.debug("SEND", "Sending stats response: header=" + formatPtr(response_ptr) +
                  " data=" + formatPtr(data_ptr) + " size=" + std::to_string(stats_str.size()));
        
        send(client_socket_, response_ptr, sizeof(ProtocolHeader), 0);
        send(client_socket_, data_ptr, stats_str.size(), 0);
    }
    
    void sendAck(uint32_t sequence_number) {
        ProtocolHeader ack;
        ProtocolHeader* ack_ptr = &ack;
        
        ack_ptr->magic = Constants::MAGIC_NUMBER;
        ack_ptr->version = Constants::PROTOCOL_VERSION;
        ack_ptr->message_type = static_cast<uint8_t>(Constants::MessageType::FILE_TRANSFER_ACK);
        ack_ptr->payload_size = 0;
        ack_ptr->sequence_number = sequence_number;
        ack_ptr->timestamp = getCurrentTimestampMs();
        
        LOG.debug("SEND", "Sending ACK seq=" + std::to_string(sequence_number) +
                  " from " + formatPtr(ack_ptr));
        
        send(client_socket_, ack_ptr, sizeof(ProtocolHeader), 0);
    }
    
    void sendError(const std::string& message) {
        ProtocolHeader error_header;
        ProtocolHeader* error_ptr = &error_header;
        
        error_ptr->magic = Constants::MAGIC_NUMBER;
        error_ptr->version = Constants::PROTOCOL_VERSION;
        error_ptr->message_type = static_cast<uint8_t>(Constants::MessageType::ERROR);
        error_ptr->payload_size = message.size();
        error_ptr->sequence_number = 0;
        error_ptr->timestamp = getCurrentTimestampMs();
        
        const char* msg_ptr = message.c_str();
        
        LOG.debug("SEND", "Sending error: " + message + " from " + formatPtr(error_ptr));
        
        send(client_socket_, error_ptr, sizeof(ProtocolHeader), 0);
        send(client_socket_, msg_ptr, message.size(), 0);
    }
    
    int client_socket_;
    std::string client_addr_;
    int client_port_;
    uint64_t bytes_received_;
    uint64_t packets_received_;
    std::chrono::steady_clock::time_point connection_start_;
    
    // Buffer pointer
    char* buffer_;
    
    // File transfer state
    std::string current_filename_;
    std::ofstream current_file_;
    uint64_t current_file_size_;
    uint64_t expected_file_size_;
    uint64_t last_bytes_for_speed_;
    std::chrono::steady_clock::time_point file_transfer_start_;
    std::chrono::steady_clock::time_point last_speed_calc_;
    double current_speed_;
    
    // Channel simulation statistics per file
    uint64_t file_bits_flipped_;
    uint64_t file_bits_total_;
};

// ============================================================================
// Server Class
// ============================================================================

class NetworkServer {
public:
    NetworkServer(int port) : port_(port), server_socket_(-1) {
        socket_ptr_ = &server_socket_;
    }
    
    ~NetworkServer() {
        stop();
    }
    
    bool start() {
        // Create socket using pointer
        *socket_ptr_ = socket(AF_INET, SOCK_STREAM, 0);
        if (*socket_ptr_ < 0) {
            LOG.error("SOCKET", "Failed to create socket: " + std::string(strerror(errno)));
            return false;
        }
        
        LOG.debug("SOCKET", "Created socket fd=" + std::to_string(*socket_ptr_) + 
                  " ptr=" + formatPtr(socket_ptr_));
        
        // Set socket options using pointer
        int opt = 1;
        int* opt_ptr = &opt;
        if (setsockopt(*socket_ptr_, SOL_SOCKET, SO_REUSEADDR, opt_ptr, sizeof(int)) < 0) {
            LOG.warn("SOCKET", "Failed to set SO_REUSEADDR");
        }
        
        // Bind socket using pointer to address structure
        struct sockaddr_in server_addr;
        struct sockaddr_in* addr_ptr = &server_addr;
        
        memset(addr_ptr, 0, sizeof(struct sockaddr_in));
        addr_ptr->sin_family = AF_INET;
        addr_ptr->sin_addr.s_addr = INADDR_ANY;
        addr_ptr->sin_port = htons(port_);
        
        LOG.debug("SOCKET", "Binding to address at " + formatPtr(addr_ptr) + 
                  " port=" + std::to_string(port_));
        
        if (bind(*socket_ptr_, reinterpret_cast<struct sockaddr*>(addr_ptr), 
                 sizeof(struct sockaddr_in)) < 0) {
            LOG.error("SOCKET", "Failed to bind to port " + std::to_string(port_) + 
                      ": " + strerror(errno));
            close(*socket_ptr_);
            return false;
        }
        
        // Listen for connections
        if (listen(*socket_ptr_, Constants::MAX_PENDING_CONNECTIONS) < 0) {
            LOG.error("SOCKET", "Failed to listen: " + std::string(strerror(errno)));
            close(*socket_ptr_);
            return false;
        }
        
        LOG.info("SERVER", "Server started on port " + std::to_string(port_));
        LOG.info("SERVER", "Waiting for connections... (Press Ctrl+C to stop)");
        
        return true;
    }
    
    void run() {
        while (g_running) {
            // Set up select for non-blocking accept
            fd_set read_fds;
            FD_ZERO(&read_fds);
            FD_SET(*socket_ptr_, &read_fds);
            
            struct timeval timeout;
            struct timeval* timeout_ptr = &timeout;
            timeout_ptr->tv_sec = 1;
            timeout_ptr->tv_usec = 0;
            
            int activity = select(*socket_ptr_ + 1, &read_fds, nullptr, nullptr, timeout_ptr);
            
            if (activity < 0 && errno != EINTR) {
                LOG.error("SELECT", "Select error: " + std::string(strerror(errno)));
                break;
            }
            
            if (activity > 0 && FD_ISSET(*socket_ptr_, &read_fds)) {
                acceptClient();
            }
        }
    }
    
    void stop() {
        if (*socket_ptr_ >= 0) {
            LOG.debug("SOCKET", "Closing server socket fd=" + std::to_string(*socket_ptr_));
            close(*socket_ptr_);
            *socket_ptr_ = -1;
        }
    }
    
    void printStats() {
        std::cout << std::endl;
        std::cout << "========================================" << std::endl;
        std::cout << "         SERVER STATISTICS              " << std::endl;
        std::cout << "========================================" << std::endl;
        
        auto uptime = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - g_stats.start_time).count();
        
        std::cout << "Uptime:              " << formatDuration(static_cast<double>(uptime)) << std::endl;
        std::cout << "Total Connections:   " << g_stats.total_connections.load() << std::endl;
        std::cout << "Active Connections:  " << g_stats.active_connections.load() << std::endl;
        std::cout << "Total Data Received: " << formatBytes(g_stats.total_bytes_received.load()) << std::endl;
        std::cout << "Total Packets:       " << g_stats.total_packets_received.load() << std::endl;
        std::cout << "Files Received:      " << g_stats.files_received.load() << std::endl;
        std::cout << "========================================" << std::endl;
        if (CHANNEL.isAutoDetect()) {
            std::cout << "    CHANNEL: AUTO-DETECT SUMMARY        " << std::endl;
        } else {
            std::cout << "    CHANNEL: SIMULATION SUMMARY         " << std::endl;
        }
        std::cout << "========================================" << std::endl;
        std::cout << "Mode:                " << (CHANNEL.isAutoDetect() ? "AUTO-DETECT" : "SIMULATION") << std::endl;
        std::cout << "SNR:                 " << std::fixed << std::setprecision(1) 
                  << CHANNEL.getSNRdB() << " dB" << std::endl;
        std::cout << "Bandwidth:           " << std::fixed << std::setprecision(2) 
                  << (CHANNEL.getBandwidthHz() / 1000000.0) << " MHz" << std::endl;
        std::cout << "Shannon Capacity:    " << std::fixed << std::setprecision(2) 
                  << (CHANNEL.getShannonCapacity() / 1000000.0) << " Mbps" << std::endl;
        std::cout << "Total Bits Sent:     " << CHANNEL.getTotalBitsTransferred() << std::endl;
        std::cout << "Total Bits Flipped:  " << CHANNEL.getTotalBitsFlipped() << std::endl;
        std::cout << "Overall BER:         " << std::scientific << std::setprecision(4) 
                  << CHANNEL.getMeasuredBER() << std::endl;
        std::cout << "Avg Throughput:      " << std::fixed << std::setprecision(2) 
                  << (CHANNEL.getActualThroughput() / 1000000.0) << " Mbps" << std::endl;
        std::cout << "Efficiency:          " << std::fixed << std::setprecision(4) 
                  << CHANNEL.getEfficiency() << " %" << std::endl;
        std::cout << "========================================" << std::endl;
    }

private:
    void acceptClient() {
        struct sockaddr_in client_addr;
        struct sockaddr_in* client_addr_ptr = &client_addr;
        socklen_t client_len = sizeof(struct sockaddr_in);
        socklen_t* client_len_ptr = &client_len;
        
        LOG.debug("ACCEPT", "Accepting connection, addr_ptr=" + formatPtr(client_addr_ptr));
        
        // Accept connection - socket fd is just an integer
        int client_socket = accept(*socket_ptr_, 
                                   reinterpret_cast<struct sockaddr*>(client_addr_ptr), 
                                   client_len_ptr);
        
        if (client_socket < 0) {
            LOG.error("ACCEPT", "Failed to accept connection: " + std::string(strerror(errno)));
            return;
        }
        
        g_stats.total_connections++;
        
        // Get client address using pointer
        char* ip_ptr = inet_ntoa(client_addr_ptr->sin_addr);
        std::string client_ip = ip_ptr;
        int client_port = ntohs(client_addr_ptr->sin_port);
        
        LOG.debug("ACCEPT", "New client socket fd=" + std::to_string(client_socket));
        
        // Handle client in a new thread, pass socket by value (it's just an int)
        std::thread client_thread([client_socket, client_ip, client_port]() {
            ClientHandler handler(client_socket, client_ip, client_port);
            handler.handle();
            // Socket is closed in handler destructor
        });
        client_thread.detach();
    }
    
    int port_;
    int server_socket_;
    int* socket_ptr_;
};

// ============================================================================
// Main Function
// ============================================================================

void printUsage(const char* program_name) {
    std::cout << "Network Performance Monitor - Server" << std::endl;
    std::cout << std::endl;
    std::cout << "Usage: " << program_name << " [options]" << std::endl;
    std::cout << std::endl;
    std::cout << "Options:" << std::endl;
    std::cout << "  -p, --port <port>   Port to listen on (default: " 
              << Constants::DEFAULT_PORT << ")" << std::endl;
    std::cout << "  -v, --verbose       Enable verbose/debug logging" << std::endl;
    std::cout << "  -h, --help          Show this help message" << std::endl;
    std::cout << std::endl;
    std::cout << "Examples:" << std::endl;
    std::cout << "  " << program_name << std::endl;
    std::cout << "  " << program_name << " --port 9000" << std::endl;
    std::cout << "  " << program_name << " --verbose" << std::endl;
}

int main(int argc, char* argv[]) {
    int port = Constants::DEFAULT_PORT;
    bool verbose = false;
    
    // Parse command line arguments using pointer arithmetic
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
        else if (arg == "-p" || arg == "--port") {
            if (i + 1 < argc) {
                char* port_str_ptr = argv[++i];
                port = std::atoi(port_str_ptr);
                if (port <= 0 || port > 65535) {
                    std::cerr << "Error: Invalid port number" << std::endl;
                    return 1;
                }
            } else {
                std::cerr << "Error: --port requires a port number" << std::endl;
                return 1;
            }
        }
        else {
            std::cerr << "Error: Unknown option: " << arg << std::endl;
            printUsage(argv[0]);
            return 1;
        }
    }
    
    // Set up logging
    LOG.setVerbose(verbose);
    
    // Set up signal handlers
    signal(SIGINT, signalHandler);
    signal(SIGTERM, signalHandler);
    
    // Print banner
    std::cout << "========================================" << std::endl;
    std::cout << "   NETWORK PERFORMANCE MONITOR SERVER   " << std::endl;
    std::cout << "========================================" << std::endl;
    if (verbose) {
        std::cout << "   [VERBOSE MODE ENABLED]               " << std::endl;
        std::cout << "========================================" << std::endl;
    }
    std::cout << std::endl;
    
    // Print channel simulation parameters
    CHANNEL.printParameters();
    std::cout << std::endl;
    
    // Create and start server
    NetworkServer server(port);
    NetworkServer* server_ptr = &server;
    
    LOG.debug("MAIN", "Server object at " + formatPtr(server_ptr));
    
    if (!server_ptr->start()) {
        return 1;
    }
    
    server_ptr->run();
    server_ptr->printStats();
    
    LOG.info("SERVER", "Server stopped.");
    return 0;
}
