// Network Performance Monitor - Server Component
// TCP server that receives files and displays network statistics
//
// Compile: g++ -std=c++11 -o netserver network_server.cpp -pthread
// Run: ./netserver --help

#include "common.h"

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
#include <condition_variable>
#include <cstdio>
#include <set>
#include <sys/stat.h>

// ============================================================================
// Constants
// ============================================================================

namespace Constants {
    constexpr int MAX_PENDING_CONNECTIONS = 5;
    constexpr int BUFFER_SIZE = 4096;
}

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

struct ChannelConfig {
    bool auto_detect = false;       // Read the SNR from the WiFi card instead of using snr_db
    double snr_db = 20.0;           // Signal-to-noise ratio in dB
    double bandwidth_hz = 1000000;  // Channel bandwidth in Hz
    bool bit_errors = true;         // Flip bits in received files at the theoretical BER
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
            info.valid = noise > -200;  // Drivers report -256 when they cannot measure noise
        }
        
        wireless_file.close();
        return info;
    }
    
    // Get current SNR in dB (auto-detect or simulated)
    double getSNRdB() const {
        if (config_.auto_detect && wifi_info_.valid) {
            return wifi_info_.snr_db;
        }
        return config_.snr_db;
    }
    
    double getBandwidthHz() const { return config_.bandwidth_hz; }
    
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
        if (config_.auto_detect) {
            return 0;  // Real network - TCP guarantees no bit errors at app layer
        }
        
        if (!config_.bit_errors) {
            return 0;
        }
        
        double ber = getTheoreticalBER();
        if (ber <= 0) {
            return 0;
        }
        
        // Jump straight from one error to the next (the gaps are geometrically
        // distributed) instead of drawing a random number for every bit
        thread_local std::mt19937_64 rng{std::random_device{}()};
        std::uniform_real_distribution<double> dist(0.0, 1.0);
        const double log_no_error = std::log1p(-ber);
        const double total_bits = size * 8.0;
        uint64_t bits_flipped = 0;
        
        double position = std::floor(std::log(1.0 - dist(rng)) / log_no_error);
        while (position < total_bits) {
            uint64_t bit = static_cast<uint64_t>(position);
            data[bit / 8] ^= static_cast<char>(1 << (bit % 8));
            bits_flipped++;
            position += 1 + std::floor(std::log(1.0 - dist(rng)) / log_no_error);
        }
        
        return bits_flipped;
    }
    
    // Track statistics
    void addTransferStats(uint64_t bytes, uint64_t bits_flipped, double duration_sec) {
        total_bits_transferred_ += bytes * 8;
        total_bits_flipped_ += bits_flipped;
        total_transfer_us_ += static_cast<uint64_t>(duration_sec * 1e6);
    }
    
    // Get actual throughput in bits per second
    double getActualThroughput() const {
        if (total_transfer_us_ == 0) return 0;
        return total_bits_transferred_ * 1e6 / total_transfer_us_;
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
    
    // Call before any client connects; the settings are read without locking
    void configure(const ChannelConfig& config) { config_ = config; }
    
    // Get WiFi info
    const WiFiSignalInfo& getWiFiInfo() const { return wifi_info_; }
    
    // Check if using auto-detect mode
    bool isAutoDetect() const { return config_.auto_detect; }
    
    // Print simulation parameters
    void printParameters() {
        if (config_.auto_detect) {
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
                std::cout << "│  Note:             Falling back to SNR " << config_.snr_db << " dB" << std::endl;
            }
            std::cout << "│  Bandwidth:        " << std::fixed << std::setprecision(2)
                      << (config_.bandwidth_hz / 1000000.0) << " MHz (set with --bandwidth)" << std::endl;
            std::cout << "│  Bit Errors:       DISABLED (TCP guarantees delivery)" << std::endl;
            std::cout << "└──────────────────────────────────────────────────────────┘" << std::endl;
        } else {
            std::cout << "┌─ CHANNEL: SIMULATION MODE ──────────────────────────────┐" << std::endl;
            std::cout << "│  SNR:              " << std::fixed << std::setprecision(1) 
                      << config_.snr_db << " dB" << std::endl;
            std::cout << "│  Bandwidth:        " << std::fixed << std::setprecision(2)
                      << (config_.bandwidth_hz / 1000000.0) << " MHz" << std::endl;
            std::cout << "│  Shannon Capacity: " << std::fixed << std::setprecision(2) 
                      << (getShannonCapacity() / 1000000.0) << " Mbps (theoretical max)" << std::endl;
            std::cout << "│  Theoretical BER:  " << std::scientific << std::setprecision(2) 
                      << getTheoreticalBER() << std::endl;
            std::cout << "│  Bit Errors:       " << (config_.bit_errors ? "ENABLED" : "DISABLED") << std::endl;
            std::cout << "└──────────────────────────────────────────────────────────┘" << std::endl;
        }
    }

private:
    ChannelSimulation() {}
    
    ChannelConfig config_;
    
    // Atomic: every client thread adds to these
    std::atomic<uint64_t> total_bits_transferred_{0};
    std::atomic<uint64_t> total_bits_flipped_{0};
    std::atomic<uint64_t> total_transfer_us_{0};
    WiFiSignalInfo wifi_info_;
};

// Global channel simulation reference
#define CHANNEL ChannelSimulation::getInstance()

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

std::string format(double value, int decimals) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(decimals) << value;
    return oss.str();
}

std::string formatScientific(double value) {
    std::ostringstream oss;
    oss << std::scientific << std::setprecision(2) << value;
    return oss.str();
}

constexpr int BOX_WIDTH = 58;

std::string boxLine(const char* left, const char* right) {
    std::string line = std::string("  ") + left;
    for (int i = 0; i < BOX_WIDTH; i++) line += "─";
    return line + right + "\n";
}

std::string boxRow(const std::string& label, const std::string& value = "") {
    std::ostringstream oss;
    oss << "  │  " << std::left << std::setw(20) << label
        << std::setw(BOX_WIDTH - 22) << value << "│\n";
    return oss.str();
}

// Clients choose the filename, so accept only a plain name: no path that leaves
// received_files/ and no control characters that would reach the terminal
bool isSafeFilename(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (unsigned char ch : name) {
        if (ch == '/' || ch == '\\' || ch < 0x20 || ch == 0x7F) return false;
    }
    return true;
}

// Progress bar helper - prints progress at 25%, 50%, 75%, 100% milestones
void printProgressBar(uint64_t current, uint64_t total, double speed, int& last_milestone) {
    double progress = (total > 0) ? (static_cast<double>(current) / total) : 0;
    if (progress > 1.0) progress = 1.0;
    
    int percent = static_cast<int>(progress * 100);
    int milestone = percent / 25;  // 0, 1, 2, 3, 4 (for 0%, 25%, 50%, 75%, 100%)
    
    // Only print at new milestones
    if (milestone > last_milestone) {
        last_milestone = milestone;
        
        std::ostringstream out;
        const int BAR_WIDTH = 20;
        int filled = static_cast<int>(progress * BAR_WIDTH);
        
        out << "  │  ";
        for (int i = 0; i < BAR_WIDTH; i++) {
            if (i < filled) out << "█";
            else out << "░";
        }
        out << "  " << std::setw(3) << percent << "% | " 
                  << formatBytes(current) << " | "
                  << formatBytes(static_cast<uint64_t>(speed)) << "/s\n";
        std::cout << out.str() << std::flush;
    }
}

// ============================================================================
// Signal Handler
// ============================================================================

void signalHandler(int signum) {
    // Only async-signal-safe work here: logging could deadlock on its mutex
    (void)signum;
    g_running = false;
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
        , file_bits_flipped_(0)
        , file_bits_total_(0) {
        
        connection_start_ = std::chrono::steady_clock::now();
        
        // Allocate buffer using pointer
        buffer_ = new char[Constants::BUFFER_SIZE];
        LOG.debug("MEMORY", "Allocated buffer at " + formatPtr(buffer_) + 
                  " size=" + std::to_string(Constants::BUFFER_SIZE));
    }
    
    ~ClientHandler() {
        abortTransfer();
        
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
        disableNagle(client_socket_);
        
        while (g_running) {
            // Receive header using pointer
            ProtocolHeader header;
            ProtocolHeader* header_ptr = &header;
            
            LOG.debug("RECV", "Waiting for header at " + formatPtr(header_ptr));
            
            ssize_t header_received = recv(client_socket_, header_ptr, sizeof(ProtocolHeader), MSG_WAITALL);
            
            if (header_received != static_cast<ssize_t>(sizeof(ProtocolHeader))) {
                if (header_received >= 0) {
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
                break;  // The next header can no longer be located in the stream
            }
            
            bytes_received_ += header_received;
            packets_received_++;
            g_stats.total_bytes_received += header_received;
            g_stats.total_packets_received++;
            
            LOG.debug("STAT", "Bytes received: " + std::to_string(bytes_received_) + 
                      " packets: " + std::to_string(packets_received_));
            
            // Handle message using pointer to header
            if (!handleMessage(header_ptr)) {
                break;
            }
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
    // Returns false when the connection has to be closed
    bool handleMessage(ProtocolHeader* header_ptr) {
        Constants::MessageType msg_type = static_cast<Constants::MessageType>(header_ptr->message_type);
        
        LOG.debug("PROTO", "Message type=0x" + toHex(header_ptr->message_type) + 
                  " payload_size=" + std::to_string(header_ptr->payload_size) +
                  " seq=" + std::to_string(header_ptr->sequence_number));
        
        switch (msg_type) {
            case Constants::MessageType::FILE_TRANSFER_START:
                return handleFileTransferStart(header_ptr);
            case Constants::MessageType::FILE_TRANSFER_DATA:
                return handleFileTransferData(header_ptr);
            default:
                break;
        }
        
        // The remaining messages carry no payload; skip one if it is there
        if (!skipPayload(header_ptr->payload_size)) {
            return false;
        }
        
        switch (msg_type) {
            case Constants::MessageType::PING_REQUEST:
                handlePing(header_ptr);
                return true;
            case Constants::MessageType::FILE_TRANSFER_END:
                return handleFileTransferEnd(header_ptr);
            case Constants::MessageType::STATS_REQUEST:
                handleStatsRequest(header_ptr);
                return true;
            default:
                LOG.warn("PROTO", "Unknown message type: 0x" + toHex(header_ptr->message_type));
                return true;
        }
    }
    
    bool skipPayload(uint32_t remaining) {
        while (remaining > 0) {
            ssize_t received = recv(client_socket_, buffer_,
                                    std::min<uint32_t>(remaining, Constants::BUFFER_SIZE), 0);
            if (received <= 0) return false;
            remaining -= received;
        }
        return true;
    }
    
    // Closes and deletes a file that was not received completely
    void abortTransfer() {
        if (current_file_.is_open()) {
            current_file_.close();
            std::remove(("received_files/" + current_filename_).c_str());
            LOG.warn("FILE", "Discarded incomplete file: " + current_filename_);
        }
    }
    
    bool fail(const std::string& message) {
        LOG.error("FILE", message);
        sendError(message);
        return false;
    }
    
    void handlePing(ProtocolHeader* request_ptr) {
        LOG.info("PING", "◄── Ping #" + std::to_string(request_ptr->sequence_number) + 
                 " from " + client_addr_ + " ──► Pong sent");
        
        sendPacket(client_socket_, Constants::MessageType::PING_RESPONSE, request_ptr->sequence_number);
    }
    
    bool handleFileTransferStart(ProtocolHeader* header_ptr) {
        abortTransfer();
        
        // Payload format: [8 bytes file_size][filename...]
        uint32_t payload_size = header_ptr->payload_size;
        if (payload_size <= sizeof(uint64_t) || payload_size >= Constants::BUFFER_SIZE) {
            return fail("Invalid transfer start");
        }
        if (recv(client_socket_, buffer_, payload_size, MSG_WAITALL) != static_cast<ssize_t>(payload_size)) {
            return false;
        }
        bytes_received_ += payload_size;
        g_stats.total_bytes_received += payload_size;
        
        memcpy(&expected_file_size_, buffer_, sizeof(uint64_t));
        current_filename_ = std::string(buffer_ + sizeof(uint64_t), payload_size - sizeof(uint64_t));
        if (!isSafeFilename(current_filename_)) {
            return fail("Invalid filename");
        }
        
        std::ostringstream out;
        out << boxLine("┌", "┐") << boxRow("RECEIVING FILE") << boxLine("├", "┤")
            << boxRow("From:", client_addr_)
            << boxRow("Filename:", current_filename_)
            << boxRow("Size:", formatBytes(expected_file_size_))
            << boxLine("├", "┤");
        std::cout << out.str() << std::flush;
        
        mkdir("received_files", 0755);  // Fails harmlessly if it exists
        current_file_.clear();
        current_file_.open("received_files/" + current_filename_, std::ios::binary);
        if (!current_file_.is_open()) {
            return fail("Failed to create file");
        }
        
        current_file_size_ = 0;
        last_milestone_ = -1;
        file_transfer_start_ = std::chrono::steady_clock::now();
        file_bits_flipped_ = 0;
        file_bits_total_ = 0;
        
        sendAck(header_ptr->sequence_number);
        return true;
    }
    
    bool handleFileTransferData(ProtocolHeader* header_ptr) {
        if (!current_file_.is_open()) {
            skipPayload(header_ptr->payload_size);
            return fail("No file transfer in progress");
        }
        if (header_ptr->payload_size > expected_file_size_ - current_file_size_) {
            skipPayload(header_ptr->payload_size);
            return fail("More data than the announced file size");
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
                return false;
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
        
        double elapsed_sec = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - file_transfer_start_).count();
        double speed = (elapsed_sec > 0) ? (current_file_size_ / elapsed_sec) : 0;
        
        // Show progress bar (single line, updates in place)
        printProgressBar(current_file_size_, expected_file_size_, speed, last_milestone_);
        
        sendAck(header_ptr->sequence_number);
        return true;
    }
    
    bool handleFileTransferEnd(ProtocolHeader* header_ptr) {
        if (!current_file_.is_open()) {
            return fail("No file transfer in progress");
        }
        if (current_file_size_ != expected_file_size_) {
            return fail("File is incomplete");
        }
        current_file_.flush();
        if (!current_file_) {
            return fail("Could not write the file to disk");
        }
        current_file_.close();
        
        double duration_sec = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - file_transfer_start_).count();
        double actual_bps = (duration_sec > 0) ? (file_bits_total_ / duration_sec) : 0;
        double shannon_bps = CHANNEL.getShannonCapacity();
        double measured_ber = (file_bits_total_ > 0) ? 
            static_cast<double>(file_bits_flipped_) / file_bits_total_ : 0;
        
        CHANNEL.addTransferStats(current_file_size_, file_bits_flipped_, duration_sec);
        g_stats.files_received++;
        
        // Printed in one go so that parallel transfers do not mix their lines
        std::ostringstream out;
        out << boxLine("├", "┤")
            << boxRow("Transfer complete")
            << boxRow("Duration:", format(duration_sec * 1000, 2) + " ms")
            << boxRow("Avg Speed:", formatBytes(static_cast<uint64_t>(actual_bps / 8)) + "/s")
            << boxRow("Saved to:", "received_files/" + current_filename_)
            << boxLine("├", "┤")
            << boxRow(CHANNEL.isAutoDetect() ? "CHANNEL: AUTO-DETECT" : "CHANNEL: SIMULATION")
            << boxRow("SNR:", format(CHANNEL.getSNRdB(), 1) + " dB")
            << boxRow("Bandwidth:", format(CHANNEL.getBandwidthHz() / 1e6, 2) + " MHz")
            << boxRow("Shannon Capacity:", format(shannon_bps / 1e6, 2) + " Mbps")
            << boxRow("Actual Throughput:", format(actual_bps / 1e6, 2) + " Mbps")
            << boxRow("Total Bits:", std::to_string(file_bits_total_))
            << boxRow("Bits Flipped:", std::to_string(file_bits_flipped_))
            << boxRow("Theoretical BER:", formatScientific(CHANNEL.getTheoreticalBER()))
            << boxRow("Measured BER:", formatScientific(measured_ber))
            << boxLine("└", "┘");
        std::cout << out.str() << std::flush;
        
        LOG.info("FILE", "File saved: received_files/" + current_filename_);
        sendAck(header_ptr->sequence_number);
        return true;
    }
    
    void handleStatsRequest(ProtocolHeader* header_ptr) {
        LOG.info("STAT", "Stats request from " + client_addr_);
        
        // Build stats response
        std::ostringstream stats;
        auto uptime = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - g_stats.start_time).count();
        
        stats << "Server Uptime: " << formatDuration(static_cast<double>(uptime)) << "\n"
              << "Total Connections: " << g_stats.total_connections.load() << "\n"
              << "Active Connections: " << g_stats.active_connections.load() << "\n"
              << "Total Bytes Received: " << formatBytes(g_stats.total_bytes_received.load()) << "\n"
              << "Total Packets: " << g_stats.total_packets_received.load() << "\n"
              << "Files Received: " << g_stats.files_received.load();
        
        std::string stats_str = stats.str();
        
        sendPacket(client_socket_, Constants::MessageType::STATS_RESPONSE, header_ptr->sequence_number,
                   stats_str.data(), stats_str.size());
    }
    
    void sendAck(uint32_t sequence_number) {
        sendPacket(client_socket_, Constants::MessageType::FILE_TRANSFER_ACK, sequence_number);
    }
    
    void sendError(const std::string& message) {
        sendPacket(client_socket_, Constants::MessageType::ERROR, 0, message.data(), message.size());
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
    std::chrono::steady_clock::time_point file_transfer_start_;
    int last_milestone_ = -1;
    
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
        
        // Wake client threads blocked in recv() and wait for them: they use
        // globals that are destroyed when main() returns
        std::unique_lock<std::mutex> lock(clients_mutex_);
        for (int client_socket : client_sockets_) {
            shutdown(client_socket, SHUT_RDWR);
        }
        clients_done_.wait(lock, [this]() { return client_threads_ == 0; });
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
        
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            client_sockets_.insert(client_socket);
            client_threads_++;
        }
        
        std::thread client_thread([this, client_socket, client_ip, client_port]() {
            {
                ClientHandler handler(client_socket, client_ip, client_port);
                handler.handle();
                // Forget the socket before the handler closes it and the number is reused
                std::lock_guard<std::mutex> lock(clients_mutex_);
                client_sockets_.erase(client_socket);
            }
            std::lock_guard<std::mutex> lock(clients_mutex_);
            client_threads_--;
            clients_done_.notify_all();
        });
        client_thread.detach();
    }
    
    int port_;
    int server_socket_;
    int* socket_ptr_;
    
    std::mutex clients_mutex_;
    std::condition_variable clients_done_;
    std::set<int> client_sockets_;
    int client_threads_ = 0;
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
    std::cout << "  --snr <dB>          Simulated signal-to-noise ratio (default: 20)" << std::endl;
    std::cout << "  --bandwidth <MHz>   Channel bandwidth (default: 1)" << std::endl;
    std::cout << "  --no-bit-errors     Do not flip bits in received files" << std::endl;
    std::cout << "  --auto-detect       Read the SNR from the WiFi card, no bit errors" << std::endl;
    std::cout << "  -v, --verbose       Enable verbose/debug logging" << std::endl;
    std::cout << "  -h, --help          Show this help message" << std::endl;
    std::cout << std::endl;
    std::cout << "Examples:" << std::endl;
    std::cout << "  " << program_name << std::endl;
    std::cout << "  " << program_name << " --port 9000" << std::endl;
    std::cout << "  " << program_name << " --snr 8" << std::endl;
    std::cout << "  " << program_name << " --verbose" << std::endl;
}

int main(int argc, char* argv[]) {
    int port = Constants::DEFAULT_PORT;
    bool verbose = false;
    ChannelConfig channel;
    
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
        else if (arg == "--snr" || arg == "--bandwidth") {
            char* end = nullptr;
            double value = (i + 1 < argc) ? std::strtod(argv[++i], &end) : 0;
            if (end == nullptr || end == argv[i] || *end != '\0' || !std::isfinite(value) ||
                (arg == "--bandwidth" && value <= 0)) {
                std::cerr << "Error: " << arg << " requires a valid number" << std::endl;
                return 1;
            }
            if (arg == "--snr") {
                channel.snr_db = value;
            } else {
                channel.bandwidth_hz = value * 1000000.0;
            }
        }
        else if (arg == "--no-bit-errors") {
            channel.bit_errors = false;
        }
        else if (arg == "--auto-detect") {
            channel.auto_detect = true;
        }
        else {
            std::cerr << "Error: Unknown option: " << arg << std::endl;
            printUsage(argv[0]);
            return 1;
        }
    }
    
    // Set up logging
    LOG.setVerbose(verbose);
    CHANNEL.configure(channel);
    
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
    LOG.info("SERVER", "Shutting down...");
    server_ptr->stop();
    server_ptr->printStats();
    
    LOG.info("SERVER", "Server stopped.");
    return 0;
}
