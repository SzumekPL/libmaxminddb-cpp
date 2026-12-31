#pragma once
// C++17/C++23 RAII wrapper for libmaxminddb 1.14.1: looks up IP addresses in MaxMind DB files (GeoIP2, GeoLite2).
// Errors carry the MMDB_* code (maxminddb::errc) as std::error_code. An address that is not in the database is a
// normal answer, not an error. Read-only: any number of threads may use one Database.

#if defined(_WIN32) && defined(_WINSOCKAPI_) && !defined(_WINSOCK2API_) && defined(SOCKET_ERROR)
#error "Before maxminddb.hpp, include <winsock2.h> ahead of <windows.h> or define WIN32_LEAN_AND_MEAN"
#endif

#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX // maxminddb.h includes <windows.h> through winsock2.h
#endif
#include <maxminddb.h>

#ifndef _WIN32
#include <arpa/inet.h>
#endif

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace maxminddb {

// Everything up to Metadata is shared by the C++17 and C++23 variants below: one category object, so error codes
// compare equal in a program that mixes both standards.

// The MMDB_* codes of maxminddb.h: e.code == maxminddb::errc::invalid_metadata.
enum class errc {
    file_open = MMDB_FILE_OPEN_ERROR,
    corrupt_search_tree = MMDB_CORRUPT_SEARCH_TREE_ERROR,
    invalid_metadata = MMDB_INVALID_METADATA_ERROR, // also: not a MaxMind DB file at all
    io = MMDB_IO_ERROR,
    out_of_memory = MMDB_OUT_OF_MEMORY_ERROR,
    unknown_database_format = MMDB_UNKNOWN_DATABASE_FORMAT_ERROR,
    invalid_data = MMDB_INVALID_DATA_ERROR,
    invalid_lookup_path = MMDB_INVALID_LOOKUP_PATH_ERROR,
    lookup_path_does_not_match_data = MMDB_LOOKUP_PATH_DOES_NOT_MATCH_DATA_ERROR, // the record has no such value
    invalid_node_number = MMDB_INVALID_NODE_NUMBER_ERROR,                         // never given here
    ipv6_lookup_in_ipv4_database = MMDB_IPV6_LOOKUP_IN_IPV4_DATABASE_ERROR,
    invalid_network_address = MMDB_INVALID_NETWORK_ADDRESS_ERROR, // a sockaddr that is not IPv4 or IPv6
    decoder_limit = MMDB_DECODER_LIMIT_ERROR,
};

} // namespace maxminddb

template <>
struct std::is_error_code_enum<maxminddb::errc> : std::true_type {};

namespace maxminddb {

// name() "libmaxminddb", message() from MMDB_strerror.
inline const std::error_category& category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "libmaxminddb"; }
        std::string message(int c) const override { return MMDB_strerror(c); }
    };
    static const Category c;
    return c;
}

inline std::error_code make_error_code(errc e) noexcept { return {static_cast<int>(e), category()}; }

struct Error {
    std::error_code code; // compare: e.code == maxminddb::errc::file_open
    std::string message;  // code.message(), with the system's reason for a file that does not open
};

// The type of a value in the database.
enum class Type {
    String = MMDB_DATA_TYPE_UTF8_STRING,
    Double = MMDB_DATA_TYPE_DOUBLE,
    Bytes = MMDB_DATA_TYPE_BYTES,
    Uint16 = MMDB_DATA_TYPE_UINT16,
    Uint32 = MMDB_DATA_TYPE_UINT32,
    Map = MMDB_DATA_TYPE_MAP,
    Int32 = MMDB_DATA_TYPE_INT32,
    Uint64 = MMDB_DATA_TYPE_UINT64,
    Uint128 = MMDB_DATA_TYPE_UINT128,
    Array = MMDB_DATA_TYPE_ARRAY,
    Bool = MMDB_DATA_TYPE_BOOLEAN,
    Float = MMDB_DATA_TYPE_FLOAT,
};

struct Uint128 {
    std::uint64_t high = 0;
    std::uint64_t low = 0;
    friend bool operator==(const Uint128& a, const Uint128& b) noexcept { return a.high == b.high && a.low == b.low; }
    friend bool operator!=(const Uint128& a, const Uint128& b) noexcept { return !(a == b); }
};

using Bytes = std::vector<std::uint8_t>;

// A copy of a value with everything inside it. Owns its data: it does not need the Database any more.
struct Member;
struct Value {
    using Array = std::vector<Value>;
    using Map = std::vector<Member>; // in the order of the file

    std::variant<std::string, double, Bytes, std::uint16_t, std::uint32_t, Map, std::int32_t, std::uint64_t, Uint128,
                 Array, bool, float>
        data;

    // NULL when the value has another type: if (auto* s = v.as<std::string>()). Or std::visit over data.
    template <class T>
    const T* as() const noexcept
    {
        return std::get_if<T>(&data);
    }
    // The value under a key; NULL when there is none or this is not a map.
    inline const Value* find(std::string_view key) const noexcept;
};
struct Member {
    std::string key;
    Value value;
};
inline const Value* Value::find(std::string_view key) const noexcept
{
    if (const Map* map = as<Map>())
        for (const Member& m : *map)
            if (m.key == key)
                return &m.value;
    return nullptr;
}

struct Metadata {
    std::string databaseType; // "GeoLite2-City"
    std::vector<std::string> languages;
    std::vector<std::pair<std::string, std::string>> description; // language, text
    std::chrono::system_clock::time_point buildTime;
    int ipVersion = 0; // 4: only IPv4 addresses, 6: both
    std::uint32_t nodeCount = 0;
    int recordSize = 0; // bits: 24, 28 or 32
    int formatMajor = 0;
    int formatMinor = 0;
};

namespace shared {

// The open database. MMDB_entry_s points at the MMDB_s, so it must never move: always in a shared_ptr.
struct Handle {
    MMDB_s db{};
    bool open = false;

    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle()
    {
        if (open)
            MMDB_close(&db);
    }
};

struct FreeList {
    void operator()(MMDB_entry_data_list_s* list) const noexcept { MMDB_free_entry_data_list(list); }
};

inline Uint128 uint128(const MMDB_entry_data_s& d) noexcept
{
    Uint128 v;
#if MMDB_UINT128_IS_BYTE_ARRAY
    for (int i = 0; i < 8; ++i) {
        v.high = v.high << 8 | d.uint128[i];
        v.low = v.low << 8 | d.uint128[i + 8];
    }
#else
    v.high = static_cast<std::uint64_t>(d.uint128 >> 64);
    v.low = static_cast<std::uint64_t>(d.uint128);
#endif
    return v;
}

// Turns the flat list of MMDB_get_entry_data_list into a tree; `next` moves past the value. False: damaged data (C
// checks neither that a map key is a string nor that the type exists). C limits the depth to 512.
inline bool build(const MMDB_entry_data_list_s*& next, Value& out)
{
    if (!next)
        return false;
    const MMDB_entry_data_s& d = next->entry_data;
    next = next->next;
    switch (d.type) {
    case MMDB_DATA_TYPE_UTF8_STRING: out.data.emplace<std::string>(d.utf8_string, d.data_size); return true;
    case MMDB_DATA_TYPE_DOUBLE: out.data = d.double_value; return true;
    case MMDB_DATA_TYPE_BYTES: out.data.emplace<Bytes>(d.bytes, d.bytes + d.data_size); return true;
    case MMDB_DATA_TYPE_UINT16: out.data = d.uint16; return true;
    case MMDB_DATA_TYPE_UINT32: out.data = d.uint32; return true;
    case MMDB_DATA_TYPE_INT32: out.data = d.int32; return true;
    case MMDB_DATA_TYPE_UINT64: out.data = d.uint64; return true;
    case MMDB_DATA_TYPE_UINT128: out.data = uint128(d); return true;
    case MMDB_DATA_TYPE_BOOLEAN: out.data = d.boolean; return true;
    case MMDB_DATA_TYPE_FLOAT: out.data = d.float_value; return true;
    case MMDB_DATA_TYPE_ARRAY: {
        auto& items = out.data.emplace<Value::Array>();
        for (std::uint32_t i = 0; i < d.data_size; ++i)
            if (!build(next, items.emplace_back()))
                return false;
        return true;
    }
    case MMDB_DATA_TYPE_MAP: {
        auto& members = out.data.emplace<Value::Map>();
        for (std::uint32_t i = 0; i < d.data_size; ++i) {
            if (!next || next->entry_data.type != MMDB_DATA_TYPE_UTF8_STRING)
                return false;
            Member& m = members.emplace_back();
            m.key.assign(next->entry_data.utf8_string, next->entry_data.data_size);
            next = next->next;
            if (!build(next, m.value))
                return false;
        }
        return true;
    }
    default: return false;
    }
}

} // namespace shared
} // namespace maxminddb

// C++23: std::expected and std::span. Older: the header-only tl::expected and span-lite (which
// itself uses std::span in C++20), fetched by CMake and installed next to this header.
// Each variant opens its own inline namespace, so a program mixing C++17 and C++23 targets gets
// distinct symbols instead of one inline function name with two different return types.
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <expected>
#include <span>
namespace maxminddb { inline namespace cxx23 {
using std::expected;
using std::span;
using std::unexpected;
#else
#include <nonstd/span.hpp>
#include <tl/expected.hpp>
namespace maxminddb { inline namespace cxx17 {
using nonstd::span;
using tl::expected;
using tl::unexpected;
#endif

template <class T>
using Result = expected<T, Error>;

// The exception API for every function: throws std::system_error(code, message).
template <class T>
T orThrow(Result<T> r)
{
    if (!r) {
        const Error& e = r.error();
        if (e.message == e.code.message())
            throw std::system_error(e.code); // what() would repeat the same text twice
        throw std::system_error(e.code, e.message);
    }
    if constexpr (!std::is_void_v<T>)
        return std::move(*r);
}

namespace detail {

inline unexpected<Error> fail(errc e) { return unexpected<Error>(Error{e, make_error_code(e).message()}); }
inline unexpected<Error> fail(int mmdb) { return fail(static_cast<errc>(mmdb)); }
inline unexpected<Error> fail(std::errc e, const char* why)
{
    return unexpected<Error>(Error{std::make_error_code(e), why});
}

template <class T> // sizeof: __int128 also counts as integral in the gnu++ mode of GCC
inline constexpr bool isInteger =
    std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char> && sizeof(T) <= 8;

inline std::string pathText(std::string_view key) { return std::string(key); }
template <class I, std::enable_if_t<isInteger<I>, int> = 0>
std::string pathText(I index)
{
    return std::to_string(index);
}

} // namespace detail

// A value in the database, usually the record of an address. Cheap to copy; it keeps the file open, so it may outlive
// the Database. Only a std::string_view or span read from it must not outlive the last of them: Database, its copies
// and its Records.
class Record {
public:
    // The value under a path: get<std::string_view>("country", "iso_code"), get<double>("location", "latitude"),
    // get<std::string>("subdivisions", 0, "iso_code"); index -1 is the last one. No path: this value itself.
    // T: std::string_view, std::string, any integer up to 64 bits, Uint128, double, float, bool,
    // span<const std::uint8_t>, Bytes, Record (a map or array to read further), Value (a copy of the whole tree).
    // Integers convert when the number fits and float to double; nothing else converts.
    // Errors: lookup_path_does_not_match_data (no such value: for a default use .value_or()),
    // invalid_lookup_path (an index that does not fit in a long), std::errc::invalid_argument (the value has another
    // type, or a NUL in the path), std::errc::result_out_of_range, invalid_data and decoder_limit (damaged file),
    // out_of_memory.
    template <class T, class... Path>
    Result<T> get(const Path&... path) const
    {
        const std::array<std::string, sizeof...(Path)> texts{detail::pathText(path)...};
        std::array<const char*, sizeof...(Path) + 1> pointers{};
        for (std::size_t i = 0; i < texts.size(); ++i) {
            if (texts[i].find('\0') != std::string::npos) // C would take the text before it for the key
                return detail::fail(std::errc::invalid_argument, "a NUL character in the path");
            pointers[i] = texts[i].c_str();
        }
        if (!handle_)
            return detail::fail(std::errc::invalid_argument, "the Record was moved from");
        MMDB_entry_s start{&handle_->db, offset_};
        MMDB_entry_data_s d;
        if (const int e = MMDB_aget_value(&start, &d, pointers.data()))
            return detail::fail(e);
        return convert<T>(d);
    }

    // Of the value itself; Errors: invalid_data.
    Result<Type> type() const
    {
        return data([](const MMDB_entry_data_s& d) { return static_cast<Type>(d.type); });
    }
    // Members of a map, items of an array, bytes of a string or of Bytes; 0 for the others.
    Result<std::size_t> size() const
    {
        return data([](const MMDB_entry_data_s& d) {
            const bool sized = d.type == MMDB_DATA_TYPE_MAP || d.type == MMDB_DATA_TYPE_ARRAY ||
                               d.type == MMDB_DATA_TYPE_UTF8_STRING || d.type == MMDB_DATA_TYPE_BYTES;
            return static_cast<std::size_t>(sized ? d.data_size : 0);
        });
    }

private:
    friend class Database;
    Record(std::shared_ptr<const shared::Handle> handle, std::uint32_t offset) noexcept
        : handle_(std::move(handle)), offset_(offset)
    {
    }

    template <class F>
    auto data(F f) const -> Result<decltype(f(std::declval<const MMDB_entry_data_s&>()))>
    {
        if (!handle_)
            return detail::fail(std::errc::invalid_argument, "the Record was moved from");
        MMDB_entry_s start{&handle_->db, offset_};
        MMDB_entry_data_s d;
        const char* const none = nullptr;
        if (const int e = MMDB_aget_value(&start, &d, &none))
            return detail::fail(e);
        if (!known(d.type))
            return detail::fail(errc::invalid_data);
        return f(d);
    }

    static bool known(std::uint32_t type) noexcept // C lets any other type through
    {
        return type >= MMDB_DATA_TYPE_UTF8_STRING && type <= MMDB_DATA_TYPE_FLOAT &&
               type != MMDB_DATA_TYPE_CONTAINER && type != MMDB_DATA_TYPE_END_MARKER;
    }

    static unexpected<Error> otherType(const MMDB_entry_data_s& d)
    {
        return known(d.type) ? detail::fail(std::errc::invalid_argument, "the value has another type")
                             : detail::fail(errc::invalid_data);
    }

    template <class T>
    Result<T> convert(const MMDB_entry_data_s& d) const
    {
        if constexpr (std::is_same_v<T, std::string_view> || std::is_same_v<T, std::string>) {
            if (d.type != MMDB_DATA_TYPE_UTF8_STRING)
                return otherType(d);
            return T(d.utf8_string, d.data_size);
        } else if constexpr (std::is_same_v<T, span<const std::uint8_t>> || std::is_same_v<T, Bytes>) {
            if (d.type != MMDB_DATA_TYPE_BYTES)
                return otherType(d);
            return T(d.bytes, d.bytes + d.data_size);
        } else if constexpr (std::is_same_v<T, bool>) {
            if (d.type != MMDB_DATA_TYPE_BOOLEAN)
                return otherType(d);
            return d.boolean;
        } else if constexpr (std::is_same_v<T, float>) {
            if (d.type != MMDB_DATA_TYPE_FLOAT)
                return otherType(d);
            return d.float_value;
        } else if constexpr (std::is_same_v<T, double>) {
            if (d.type == MMDB_DATA_TYPE_FLOAT)
                return static_cast<double>(d.float_value);
            if (d.type != MMDB_DATA_TYPE_DOUBLE)
                return otherType(d);
            return d.double_value;
        } else if constexpr (std::is_same_v<T, Record>) {
            if (!known(d.type))
                return detail::fail(errc::invalid_data);
            return Record(handle_, d.offset);
        } else if constexpr (std::is_same_v<T, Value>) {
            return tree(d.offset);
        } else {
            static_assert(std::is_same_v<T, Uint128> || detail::isInteger<T>, "get<T>: see the list of types above");
            Uint128 n;
            switch (d.type) {
            case MMDB_DATA_TYPE_UINT16: n.low = d.uint16; break;
            case MMDB_DATA_TYPE_UINT32: n.low = d.uint32; break;
            case MMDB_DATA_TYPE_UINT64: n.low = d.uint64; break;
            case MMDB_DATA_TYPE_UINT128: n = shared::uint128(d); break;
            case MMDB_DATA_TYPE_INT32:
                if (d.int32 < 0) {
                    if constexpr (detail::isInteger<T> && std::is_signed_v<T>)
                        if (d.int32 >= (std::numeric_limits<T>::min)())
                            return static_cast<T>(d.int32);
                    return detail::fail(std::errc::result_out_of_range, "the number does not fit in this type");
                }
                n.low = static_cast<std::uint64_t>(d.int32);
                break;
            default: return otherType(d);
            }
            if constexpr (std::is_same_v<T, Uint128>) {
                return n;
            } else {
                if (n.high != 0 || n.low > static_cast<std::uint64_t>((std::numeric_limits<T>::max)()))
                    return detail::fail(std::errc::result_out_of_range, "the number does not fit in this type");
                return static_cast<T>(n.low);
            }
        }
    }

    Result<Value> tree(std::uint32_t offset) const
    {
        MMDB_entry_s start{&handle_->db, offset};
        MMDB_entry_data_list_s* first = nullptr;
        if (const int e = MMDB_get_entry_data_list(&start, &first))
            return detail::fail(e);
        const std::unique_ptr<MMDB_entry_data_list_s, shared::FreeList> owner(first);
        const MMDB_entry_data_list_s* next = first;
        Value v;
        if (!shared::build(next, v))
            return detail::fail(errc::invalid_data);
        return v;
    }

    std::shared_ptr<const shared::Handle> handle_;
    std::uint32_t offset_;
};

// The answer for one address.
struct Lookup {
    std::optional<Record> record; // empty: the address is not in the database
    int prefixLength;             // of the network this answer covers: 24 for 1.2.3.0/24. For an IPv4 address 0..32, also
                                  // in an IPv6 database, where C counts 96 bits more
};

// An open database file. A copy shares the same file. After a move from it lookup() gives
// std::errc::invalid_argument and metadata() an empty Metadata.
class Database {
public:
    // Errors: file_open, io (an empty file; on Linux also a folder), invalid_metadata (another format, or a file cut
    // short), lookup_path_does_not_match_data (metadata without one of its keys), unknown_database_format,
    // corrupt_search_tree, invalid_data, out_of_memory, std::errc::invalid_argument (a NUL or bad Unicode in the path).
    static Result<Database> open(const std::filesystem::path& path)
    {
        if (path.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos)
            return detail::fail(std::errc::invalid_argument, "a NUL character in the file name");
#ifdef _WIN32
        std::string name; // C wants UTF-8 here
        try {
            const auto utf8 = path.u8string();
            name.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
        } catch (const std::system_error&) {
            return detail::fail(std::errc::invalid_argument, "the file name is not valid Unicode");
        }
        SetLastError(0);
#else
        const std::string& name = path.native();
        errno = 0;
#endif
        auto handle = std::make_shared<shared::Handle>();
        if (const int e = MMDB_open(name.c_str(), MMDB_MODE_MMAP, &handle->db)) {
#ifdef _WIN32
            const std::error_code reason(static_cast<int>(GetLastError()), std::system_category());
#else
            const std::error_code reason(errno, std::generic_category());
#endif
            Error error{static_cast<errc>(e), MMDB_strerror(e)};
            if (reason && (e == MMDB_FILE_OPEN_ERROR || e == MMDB_IO_ERROR))
                error.message += ": " + reason.message();
            return unexpected<Error>(std::move(error));
        }
        handle->open = true;
        using std::chrono::system_clock;
        const auto last = std::chrono::duration_cast<std::chrono::seconds>((system_clock::duration::max)()).count();
        if (handle->db.metadata.build_epoch > static_cast<std::uint64_t>(last))
            return detail::fail(errc::invalid_metadata); // after the year 2262 or later: buildTime could not hold it
        return Database(std::move(handle));
    }

    // "1.2.3.4" or an IPv6 address. Only a full numeric address: never a host name, so nothing is asked of DNS, and
    // none of the short, octal or hexadecimal forms C accepts ("1.2.3", "0x7f.1"), nor a zone ("fe80::1%eth0").
    // Errors: std::errc::invalid_argument (the text), ipv6_lookup_in_ipv4_database, corrupt_search_tree.
    Result<Lookup> lookup(std::string_view address) const
    {
        char text[INET6_ADDRSTRLEN + 1] = {};
        if (address.size() < sizeof text && address.find_first_not_of("0123456789abcdefABCDEF:.") == address.npos) {
            address.copy(text, address.size());
            std::array<std::uint8_t, 4> v4;
            std::array<std::uint8_t, 16> v6;
            if (inet_pton(AF_INET, text, v4.data()) == 1)
                return lookup(v4);
            // Windows reads the end of "::ffff:010.0.0.1" as 10, Linux refuses it as octal: so do we.
            if (inet_pton(AF_INET6, text, v6.data()) == 1 &&
                (address.find('.') == address.npos || inet_pton(AF_INET, text + address.rfind(':') + 1, v4.data()) == 1))
                return lookup(v6);
        }
        return detail::fail(std::errc::invalid_argument, "not an IPv4 or IPv6 address");
    }

    // The bytes in network order: {1, 2, 3, 4} is 1.2.3.4.
    Result<Lookup> lookup(const std::array<std::uint8_t, 4>& address) const
    {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        std::memcpy(&a.sin_addr, address.data(), address.size());
        return find(reinterpret_cast<const sockaddr*>(&a), true);
    }
    Result<Lookup> lookup(const std::array<std::uint8_t, 16>& address) const
    {
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        std::memcpy(&a.sin6_addr, address.data(), address.size());
        return find(reinterpret_cast<const sockaddr*>(&a), false);
    }

    // From accept() or getpeername(): a sockaddr_in or sockaddr_in6, as sa_family says; the port does not matter.
    // Errors: invalid_network_address (another family).
    Result<Lookup> lookup(const sockaddr& address) const { return find(&address, address.sa_family == AF_INET); }

    Metadata metadata() const
    {
        Metadata out;
        if (!handle_)
            return out;
        const MMDB_metadata_s& m = handle_->db.metadata;
        out.databaseType = m.database_type;
        for (std::size_t i = 0; i < m.languages.count; ++i)
            out.languages.emplace_back(m.languages.names[i]);
        for (std::size_t i = 0; i < m.description.count; ++i)
            out.description.emplace_back(m.description.descriptions[i]->language,
                                         m.description.descriptions[i]->description);
        out.buildTime += std::chrono::seconds(static_cast<std::int64_t>(m.build_epoch));
        out.ipVersion = m.ip_version;
        out.nodeCount = m.node_count;
        out.recordSize = m.record_size;
        out.formatMajor = m.binary_format_major_version;
        out.formatMinor = m.binary_format_minor_version;
        return out;
    }

private:
    explicit Database(std::shared_ptr<const shared::Handle> handle) noexcept : handle_(std::move(handle)) {}

    Result<Lookup> find(const sockaddr* address, bool v4) const
    {
        if (!handle_)
            return detail::fail(std::errc::invalid_argument, "the Database was moved from");
        const MMDB_s& db = handle_->db;
        int e = MMDB_SUCCESS;
        const MMDB_lookup_result_s r = MMDB_lookup_sockaddr(&db, address, &e);
        if (e != MMDB_SUCCESS)
            return detail::fail(e);
        int prefix = r.netmask;
        if (v4 && db.metadata.ip_version == 6)
            prefix = prefix > 96 ? prefix - 96 : 0; // less than 96: one answer for the whole of IPv4 and more
        if (!r.found_entry)
            return Lookup{std::nullopt, prefix};
        if (r.entry.offset >= db.data_section_size) // a tree deeper than the address: C calls this found
            return detail::fail(errc::corrupt_search_tree);
        return Lookup{Record(handle_, r.entry.offset), prefix};
    }

    std::shared_ptr<const shared::Handle> handle_;
};

}} // namespace maxminddb::cxx23 or maxminddb::cxx17
