#include "protocol.hpp"

#include <cerrno>
#include <cstring>
#include <unistd.h>

const char* io_status_name(IoStatus s) {
    switch (s) {
        case IoStatus::Ok: return "ok";
        case IoStatus::CleanEof: return "clean EOF";
        case IoStatus::Truncated: return "truncated message (premature EOF)";
        case IoStatus::IoError: return "I/O error";
        case IoStatus::BadLength: return "invalid message length";
        case IoStatus::BadType: return "unknown message type";
    }
    return "?";
}

IoStatus read_all(int fd, void* buf, std::size_t n) {
    auto* p = static_cast<std::uint8_t*>(buf);
    std::size_t got = 0;
    while (got < n) {
        ssize_t r = ::read(fd, p + got, n - got);
        if (r > 0) {
            got += static_cast<std::size_t>(r);
        } else if (r == 0) {
            return got == 0 ? IoStatus::CleanEof : IoStatus::Truncated;
        } else if (errno == EINTR) {
            continue;
        } else {
            return IoStatus::IoError;
        }
    }
    return IoStatus::Ok;
}

bool write_all(int fd, const void* buf, std::size_t n) {
    auto* p = static_cast<const std::uint8_t*>(buf);
    std::size_t sent = 0;
    while (sent < n) {
        ssize_t w = ::write(fd, p + sent, n - sent);
        if (w >= 0) {
            sent += static_cast<std::size_t>(w);
        } else if (errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

static bool valid_type(std::uint8_t t) {
    return t >= static_cast<std::uint8_t>(MsgType::Path) &&
           t <= static_cast<std::uint8_t>(MsgType::Error);
}

bool send_message(int fd, MsgType type, const std::vector<std::uint8_t>& payload) {
    if (payload.size() > kMaxPayload) {
        errno = EMSGSIZE;
        return false;
    }
    std::uint8_t header[kHeaderSize];
    header[0] = static_cast<std::uint8_t>(type);
    std::uint32_t len = static_cast<std::uint32_t>(payload.size());
    std::memcpy(header + 1, &len, sizeof len);
    if (!write_all(fd, header, kHeaderSize)) return false;
    return write_all(fd, payload.data(), payload.size());
}

IoStatus recv_message(int fd, MsgType& type, std::vector<std::uint8_t>& payload) {
    std::uint8_t header[kHeaderSize];
    IoStatus s = read_all(fd, header, kHeaderSize);
    if (s != IoStatus::Ok) return s;  // CleanEof here = peer closed between messages

    if (!valid_type(header[0])) return IoStatus::BadType;
    std::uint32_t len = 0;
    std::memcpy(&len, header + 1, sizeof len);
    if (len > kMaxPayload) return IoStatus::BadLength; 

    payload.assign(len, 0);
    s = read_all(fd, payload.data(), len);
    if (s == IoStatus::CleanEof) s = IoStatus::Truncated;  // header arrived, body did not
    if (s != IoStatus::Ok) return s;
    type = static_cast<MsgType>(header[0]);
    return IoStatus::Ok;
}

namespace {

struct ByteWriter {
    std::vector<std::uint8_t> buf;
    void put(const void* src, std::size_t n) {
        const auto* p = static_cast<const std::uint8_t*>(src);
        buf.insert(buf.end(), p, p + n);
    }
    void u8(std::uint8_t v) { put(&v, sizeof v); }
    void u32(std::uint32_t v) { put(&v, sizeof v); }
    void u64(std::uint64_t v) { put(&v, sizeof v); }
};

struct ByteReader {
    const std::uint8_t* p;
    std::size_t left;
    explicit ByteReader(const std::vector<std::uint8_t>& v) : p(v.data()), left(v.size()) {}
    bool get(void* dst, std::size_t n) {
        if (n > left) return false;
        if (n > 0) std::memcpy(dst, p, n);
        p += n;
        left -= n;
        return true;
    }
    bool u32(std::uint32_t& v) { return get(&v, sizeof v); }
    bool u64(std::uint64_t& v) { return get(&v, sizeof v); }
};

} 

std::vector<std::uint8_t> encode_path(const std::string& path) {
    ByteWriter w;
    w.u32(static_cast<std::uint32_t>(path.size()));
    w.put(path.data(), path.size());
    return std::move(w.buf);
}

bool decode_path(const std::vector<std::uint8_t>& payload, std::string& path) {
    ByteReader r(payload);
    std::uint32_t len = 0;
    if (!r.u32(len) || len == 0 || len > kMaxPathLen || r.left != len) return false;
    path.assign(reinterpret_cast<const char*>(r.p), len);
    return true;
}

std::vector<std::uint8_t> encode_array(const ArrayMsg& m) {
    ByteWriter w;
    w.u64(m.seq);
    w.u32(static_cast<std::uint32_t>(m.values.size()));
    w.put(m.values.data(), m.values.size() * sizeof(double));
    w.put(m.mask.data(), m.mask.size());
    return std::move(w.buf);
}

bool decode_array(const std::vector<std::uint8_t>& payload, ArrayMsg& m) {
    ByteReader r(payload);
    std::uint32_t n = 0;
    if (!r.u64(m.seq) || !r.u32(n)) return false;
    if (n == 0 || n > kMaxSamples) return false;
    if (r.left != static_cast<std::size_t>(n) * sizeof(double) + n) return false;  // exact size
    m.values.resize(n);
    m.mask.resize(n);
    if (!r.get(m.values.data(), n * sizeof(double))) return false;
    if (!r.get(m.mask.data(), n)) return false;
    for (std::uint8_t b : m.mask)
        if (b > 1) return false;
    return true;
}

std::vector<std::uint8_t> encode_worker_result(const WorkerResultMsg& m) {
    ByteWriter w;
    w.u32(m.window_id);
    w.u32(static_cast<std::uint32_t>(m.values.size()));
    w.put(m.values.data(), m.values.size() * sizeof(double));
    return std::move(w.buf);
}

bool decode_worker_result(const std::vector<std::uint8_t>& payload, WorkerResultMsg& m) {
    ByteReader r(payload);
    std::uint32_t count = 0;
    if (!r.u32(m.window_id) || !r.u32(count)) return false;
    if (count == 0 || count > kMaxSamples) return false;
    if (r.left != static_cast<std::size_t>(count) * sizeof(double)) return false;
    m.values.resize(count);
    return r.get(m.values.data(), count * sizeof(double));
}

std::vector<std::uint8_t> encode_row_result(const RowResultMsg& m) {
    ByteWriter w;
    w.u64(m.seq);
    w.u32(m.chunk_count);
    w.u32(static_cast<std::uint32_t>(m.values.size()));
    w.put(m.values.data(), m.values.size() * sizeof(double));
    return std::move(w.buf);
}

bool decode_row_result(const std::vector<std::uint8_t>& payload, RowResultMsg& m) {
    ByteReader r(payload);
    std::uint32_t count = 0;
    if (!r.u64(m.seq) || !r.u32(m.chunk_count) || !r.u32(count)) return false;
    if (count > kMaxSamples) return false; 
    if (r.left != static_cast<std::size_t>(count) * sizeof(double)) return false;
    m.values.resize(count);
    return r.get(m.values.data(), count * sizeof(double));
}

std::vector<std::uint8_t> encode_done(std::uint64_t rows) {
    ByteWriter w;
    w.u64(rows);
    return std::move(w.buf);
}

bool decode_done(const std::vector<std::uint8_t>& payload, std::uint64_t& rows) {
    ByteReader r(payload);
    return r.u64(rows) && r.left == 0;
}

std::vector<std::uint8_t> encode_error(const ErrorMsg& m) {
    ByteWriter w;
    std::string text = m.text.substr(0, kMaxErrorText);
    w.u32(m.code);
    w.u32(static_cast<std::uint32_t>(text.size()));
    w.put(text.data(), text.size());
    return std::move(w.buf);
}

bool decode_error(const std::vector<std::uint8_t>& payload, ErrorMsg& m) {
    ByteReader r(payload);
    std::uint32_t len = 0;
    if (!r.u32(m.code) || !r.u32(len) || len > kMaxErrorText || r.left != len) return false;
    m.text.assign(reinterpret_cast<const char*>(r.p), len);
    return true;
}
