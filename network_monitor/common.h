// Code shared by the client and the server: wire protocol, logging, formatting
#ifndef NPM_COMMON_H
#define NPM_COMMON_H

#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

namespace Constants {
    constexpr int DEFAULT_PORT = 8888;
    constexpr int SOCKET_TIMEOUT_SEC = 30;
    
    constexpr uint8_t PROTOCOL_VERSION = 1;
    constexpr uint32_t MAGIC_NUMBER = 0x4E504D31;  // "NPM1"
    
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
// Utility Functions
// ============================================================================

inline uint64_t getCurrentTimestampMs() {
    auto now = std::chrono::system_clock::now();
    auto duration = now.time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
}

inline std::string formatBytes(uint64_t bytes) {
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

inline std::string formatPtr(const void* ptr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << reinterpret_cast<uintptr_t>(ptr);
    return oss.str();
}

inline std::string toHex(uint32_t value) {
    std::ostringstream oss;
    oss << std::hex << std::uppercase << value;
    return oss.str();
}

// ============================================================================
// Sending
// ============================================================================

// Sends every byte. MSG_NOSIGNAL: writing to a peer that has gone away must
// return an error instead of killing the process with SIGPIPE.
inline bool sendAll(int fd, const char* data, size_t size) {
    while (size > 0) {
        ssize_t sent = send(fd, data, size, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return false;
        data += sent;
        size -= static_cast<size_t>(sent);
    }
    return true;
}

// Sends header and payload in a single write. As two small writes, Nagle's
// algorithm holds the second one until the peer's delayed ACK (about 40 ms).
inline bool sendPacket(int fd, Constants::MessageType type, uint32_t sequence_number,
                       const char* payload = nullptr, uint32_t payload_size = 0) {
    ProtocolHeader header;
    header.magic = Constants::MAGIC_NUMBER;
    header.version = Constants::PROTOCOL_VERSION;
    header.message_type = static_cast<uint8_t>(type);
    header.payload_size = payload_size;
    header.sequence_number = sequence_number;
    header.timestamp = getCurrentTimestampMs();
    
    std::vector<char> packet(sizeof(header) + payload_size);
    memcpy(packet.data(), &header, sizeof(header));
    if (payload_size > 0) {
        memcpy(packet.data() + sizeof(header), payload, payload_size);
    }
    
    LOG.debug("PROTO", "Sending type=0x" + toHex(header.message_type) +
              " seq=" + std::to_string(sequence_number) +
              " payload=" + std::to_string(payload_size));
    return sendAll(fd, packet.data(), packet.size());
}

inline void disableNagle(int fd) {
    int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

#endif
