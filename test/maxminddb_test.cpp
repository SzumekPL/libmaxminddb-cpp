// Runs raw libmaxminddb and the wrapper on the same files and addresses and asserts identical answers.
// Deliberate differences from C, each asserted below:
//  - the prefix length of an IPv4 address is 0..32 also in an IPv6 database (C: 96 more),
//  - text that is not a full numeric address ("1.2.3", "0x7f.1", "010.0.0.1", a zone) is refused,
//  - a build time that does not fit in std::chrono::system_clock is invalid_metadata,
//  - an unknown data type in a damaged file is invalid_data, and a map key must be a string.
#undef NDEBUG
#include <maxminddb.hpp>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <thread>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif

namespace fs = std::filesystem;
using maxminddb::Database;
using maxminddb::errc;
using maxminddb::Record;
using maxminddb::Value;

namespace {

const fs::path data = fs::path(TEST_DATA) / "test-data";

const auto lastSecond = static_cast<std::uint64_t>(
    std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::duration::max()).count());

struct Raw {
    MMDB_s db{};
    int status;
    explicit Raw(const fs::path& p)
    {
        const auto name = p.u8string(); // C wants UTF-8 on Windows
        status = MMDB_open(reinterpret_cast<const char*>(name.c_str()), 0, &db);
    }
    ~Raw()
    {
        if (status == MMDB_SUCCESS)
            MMDB_close(&db);
    }
};

int code(const maxminddb::Error& e)
{
    assert(e.code.category() == maxminddb::category());
    return e.code.value();
}

// The tree of the wrapper against the flat list of C.
void sameTree(const Value& v, const MMDB_entry_data_list_s*& n)
{
    assert(n);
    const MMDB_entry_data_s& d = n->entry_data;
    n = n->next;
    switch (d.type) {
    case MMDB_DATA_TYPE_UTF8_STRING: assert(*v.as<std::string>() == std::string(d.utf8_string, d.data_size)); break;
    case MMDB_DATA_TYPE_DOUBLE: assert(std::memcmp(v.as<double>(), &d.double_value, 8) == 0); break;
    case MMDB_DATA_TYPE_FLOAT: assert(std::memcmp(v.as<float>(), &d.float_value, 4) == 0); break;
    case MMDB_DATA_TYPE_BYTES: assert(*v.as<maxminddb::Bytes>() == maxminddb::Bytes(d.bytes, d.bytes + d.data_size)); break;
    case MMDB_DATA_TYPE_UINT16: assert(*v.as<std::uint16_t>() == d.uint16); break;
    case MMDB_DATA_TYPE_UINT32: assert(*v.as<std::uint32_t>() == d.uint32); break;
    case MMDB_DATA_TYPE_INT32: assert(*v.as<std::int32_t>() == d.int32); break;
    case MMDB_DATA_TYPE_UINT64: assert(*v.as<std::uint64_t>() == d.uint64); break;
    case MMDB_DATA_TYPE_UINT128: assert(*v.as<maxminddb::Uint128>() == maxminddb::shared::uint128(d)); break;
    case MMDB_DATA_TYPE_BOOLEAN: assert(*v.as<bool>() == d.boolean); break;
    case MMDB_DATA_TYPE_ARRAY:
        assert(v.as<Value::Array>()->size() == d.data_size);
        for (const Value& item : *v.as<Value::Array>())
            sameTree(item, n);
        break;
    case MMDB_DATA_TYPE_MAP:
        assert(v.as<Value::Map>()->size() == d.data_size);
        for (const maxminddb::Member& m : *v.as<Value::Map>()) {
            assert(n && n->entry_data.type == MMDB_DATA_TYPE_UTF8_STRING);
            assert(m.key == std::string(n->entry_data.utf8_string, n->entry_data.data_size));
            n = n->next;
            sameTree(m.value, n);
        }
        break;
    default: assert(!"a type the wrapper should have refused");
    }
}

struct Counts {
    int lookups = 0, found = 0, trees = 0, limits = 0;
    int refusedNodes = 0, refusedData = 0; // only by the wrapper: the last two differences above
} counts;

// One answer of C and of the wrapper for the same address.
void sameAnswer(const Raw& raw, bool v4, MMDB_lookup_result_s r, int e, const maxminddb::Result<maxminddb::Lookup>& hit)
{
    ++counts.lookups;
    if (e != 0) {
        assert(!hit && code(hit.error()) == e && hit.error().message == MMDB_strerror(e));
        return;
    }
    if (!hit) { // C calls an offset outside the file found
        assert(hit.error().code == errc::corrupt_search_tree && r.entry.offset >= raw.db.data_section_size);
        ++counts.refusedNodes;
        return;
    }
    const bool v4in6 = raw.db.metadata.ip_version == 6 && v4;
    assert(hit->prefixLength == (v4in6 ? (r.netmask > 96 ? r.netmask - 96 : 0) : r.netmask));
    assert(hit->record.has_value() == r.found_entry);
    if (!r.found_entry)
        return;
    assert(r.entry.offset < raw.db.data_section_size);
    ++counts.found;
    MMDB_entry_data_list_s* list = nullptr;
    const int s = MMDB_get_entry_data_list(&r.entry, &list);
    const auto tree = hit->record->get<Value>();
    if (tree) {
        assert(s == 0);
        const MMDB_entry_data_list_s* n = list;
        sameTree(*tree, n);
        assert(n == nullptr);
        ++counts.trees;
    } else {
        assert(tree.error().code == (s ? static_cast<errc>(s) : errc::invalid_data));
        counts.limits += tree.error().code == errc::decoder_limit;
        counts.refusedData += s == 0;
    }
    MMDB_free_entry_data_list(list);
}

// Every network of the search tree, by the address it starts with, at most `left` of them.
void walk(const Raw& raw, const Database& db, std::uint32_t node, int depth, std::array<std::uint8_t, 16>& address, int& left)
{
    MMDB_search_node_s n;
    if (left <= 0 || MMDB_read_node(&raw.db, node, &n) != MMDB_SUCCESS)
        return;
    for (const int bit : {0, 1}) {
        const auto type = bit ? n.right_record_type : n.left_record_type;
        const auto mask = static_cast<std::uint8_t>(0x80 >> depth % 8);
        address[static_cast<std::size_t>(depth / 8)] |= bit ? mask : std::uint8_t{0};
        if (type == MMDB_RECORD_TYPE_SEARCH_NODE && depth + 1 < raw.db.depth) {
            walk(raw, db, static_cast<std::uint32_t>(bit ? n.right_record : n.left_record), depth + 1, address, left);
        } else {
            --left;
            int e = 0;
            if (raw.db.depth == 32) {
                std::array<std::uint8_t, 4> v4;
                std::memcpy(v4.data(), address.data(), 4);
                sockaddr_in a{};
                a.sin_family = AF_INET;
                std::memcpy(&a.sin_addr, v4.data(), 4);
                const auto r = MMDB_lookup_sockaddr(&raw.db, reinterpret_cast<const sockaddr*>(&a), &e);
                assert(e || r.netmask == depth + 1);
                sameAnswer(raw, true, r, e, db.lookup(v4));
            } else {
                sockaddr_in6 a{};
                a.sin6_family = AF_INET6;
                std::memcpy(&a.sin6_addr, address.data(), 16);
                const auto r = MMDB_lookup_sockaddr(&raw.db, reinterpret_cast<const sockaddr*>(&a), &e);
                assert(e || r.netmask == depth + 1);
                sameAnswer(raw, false, r, e, db.lookup(address));
            }
        }
        address[static_cast<std::size_t>(depth / 8)] &= static_cast<std::uint8_t>(~mask);
    }
}

// Opens and looks up in both; any file, also a damaged one. Returns whether it opened.
bool compare(const fs::path& file, int networks = 0)
{
    const Raw raw(file);
    const auto db = Database::open(file);
    if (raw.status == MMDB_SUCCESS && raw.db.metadata.build_epoch > lastSecond) {
        assert(!db && db.error().code == errc::invalid_metadata);
        return false;
    }
    assert(raw.status == (db ? MMDB_SUCCESS : code(db.error())));
    if (!db)
        return false;

    const MMDB_metadata_s& m = raw.db.metadata;
    const auto meta = db->metadata();
    assert(meta.databaseType == m.database_type && meta.ipVersion == m.ip_version && meta.recordSize == m.record_size);
    assert(meta.nodeCount == m.node_count && meta.formatMajor == m.binary_format_major_version);
    assert(meta.formatMinor == m.binary_format_minor_version);
    assert(static_cast<std::uint64_t>(std::chrono::system_clock::to_time_t(meta.buildTime)) == m.build_epoch);
    assert(meta.languages.size() == m.languages.count && meta.description.size() == m.description.count);
    for (std::size_t i = 0; i < m.languages.count; ++i)
        assert(meta.languages[i] == m.languages.names[i]);
    for (std::size_t i = 0; i < m.description.count; ++i)
        assert(meta.description[i].first == m.description.descriptions[i]->language &&
               meta.description[i].second == m.description.descriptions[i]->description);

    for (const char* address : {"1.1.1.1", "1.1.1.3", "81.2.69.160", "0.0.0.0", "255.255.255.255", "::", "::1.1.1.1",
                                "2001:218::1", "::ffff:1.1.1.1", "ffff:ffff::ffff", "2001:0:3101:3101::",
                                // the longest forms: 39 and 45 characters
                                "0000:0000:0000:0000:0000:0000:ffff:ffff", "0000:0000:0000:0000:0000:0000:255.255.255.255"}) {
        int gai = 0, e = 0;
        const MMDB_lookup_result_s r = MMDB_lookup_string(&raw.db, address, &gai, &e);
        assert(gai == 0);
        sameAnswer(raw, !std::strchr(address, ':'), r, e, db->lookup(address));
    }
    std::array<std::uint8_t, 16> address{};
    walk(raw, *db, 0, 0, address, networks);
    return true;
}

std::string read(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void write(const fs::path& p, const std::string& bytes)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << bytes;
    out.close();
    assert(out && fs::file_size(p) == bytes.size());
}

} // namespace

int main()
{
#ifdef _MSC_VER // a failed assert prints and exits instead of opening a dialog
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif

    // --- Every test database, good and damaged ---------------------------------------------------
    int opened = 0, refused = 0;
    for (const char* folder : {"test-data", "bad-data"})
        for (const auto& f : fs::recursive_directory_iterator(fs::path(TEST_DATA) / folder))
            if (f.path().extension() == ".mmdb")
                ++(compare(f.path(), 300) ? opened : refused);
    std::printf("databases: %d opened, %d refused; %d lookups, %d found, %d trees, %d over a decoder limit\n", opened,
                refused, counts.lookups, counts.found, counts.trees, counts.limits);
    assert(opened > 20 && refused > 0 && counts.trees > 1000 && counts.limits > 0);

    // --- Values of every type --------------------------------------------------------------------
    const auto db = maxminddb::orThrow(Database::open(data / "MaxMind-DB-test-decoder.mmdb"));
    const auto hit = maxminddb::orThrow(db.lookup("1.1.1.1"));
    assert(hit.prefixLength == 24);
    const Record rec = hit.record.value();
    assert(*rec.get<std::string_view>("utf8_string") == "unicode! \xe2\x98\xaf - \xe2\x99\xab");
    assert(*rec.get<double>("double") == 42.123456);
    assert(*rec.get<float>("float") == 1.1f);
    assert(*rec.get<double>("float") == static_cast<double>(1.1f));
    assert(*rec.get<int>("uint16") == 100);
    assert(*rec.get<long long>("int32") == -268435456);
    assert(*rec.get<std::uint64_t>("uint64") == 1152921504606846976u);
    assert((*rec.get<maxminddb::Uint128>("uint128") == maxminddb::Uint128{std::uint64_t{1} << 56, 0}));
    assert(*rec.get<bool>("boolean"));
    assert((*rec.get<maxminddb::Bytes>("bytes") == maxminddb::Bytes{0, 0, 0, 42}));
    assert(rec.get<maxminddb::span<const std::uint8_t>>("bytes")->size() == 4);
    assert(*rec.get<int>("array", 0) == 1 && *rec.get<int>("array", -1) == 3);
    assert(*rec.get<std::string>("map", "mapX", "utf8_stringX") == "hello");
    assert(*rec.get<Record>("map", "mapX")->get<int>("arrayX", 1) == 8);
    assert(*rec.get<Value>()->find("map")->find("mapX")->find("utf8_stringX")->as<std::string>() == "hello");
    assert(*rec.get<Value>("map", "mapX", "utf8_stringX")->as<std::string>() == "hello");
    assert(rec.get<Value>("map", "mapX")->find("arrayX")->as<Value::Array>()->size() == 3);
    assert(*rec.get<Record>("utf8_string")->size() == 18 && *rec.get<Record>("bytes")->size() == 4);
    assert(*rec.get<Record>("uint16")->size() == 0);

    // The largest numbers: no bit may get lost.
    constexpr auto all = std::numeric_limits<std::uint64_t>::max();
    const Record largest = db.lookup("255.255.255.255")->record.value();
    assert(*largest.get<int>("uint16") == 0xffff && *largest.get<std::uint32_t>("uint32") == 0xffffffff);
    assert(*largest.get<int>("int32") == 0x7fffffff && *largest.get<std::uint64_t>("uint64") == all);
    assert((*largest.get<maxminddb::Uint128>("uint128") == maxminddb::Uint128{all, all}));
    // No test database has a uint128 with different bytes, and sameTree() above relies on this function.
    MMDB_entry_data_s wide{};
#if MMDB_UINT128_IS_BYTE_ARRAY
    for (std::uint8_t i = 0; i < 16; ++i)
        wide.uint128[i] = i;
#else
    for (unsigned i = 0; i < 16; ++i)
        wide.uint128 = wide.uint128 << 8 | i;
#endif
    assert((maxminddb::shared::uint128(wide) == maxminddb::Uint128{0x0001020304050607, 0x08090a0b0c0d0e0f}));
#ifdef __SIZEOF_INT128__ // an integer for GCC in its gnu++ mode, but get<T> has Uint128 for it
    static_assert(!maxminddb::detail::isInteger<__int128> && !maxminddb::detail::isInteger<unsigned __int128>);
#endif

    // --- Wrong paths, types and ranges -----------------------------------------------------------
    for (const auto& e : {rec.get<int>("no such key"), rec.get<int>("array", 3), rec.get<int>("array", -4),
                          rec.get<int>("uint16", "deeper")})
        assert(e.error().code == errc::lookup_path_does_not_match_data);
    assert(rec.get<std::string_view>("no such key").value_or("default") == "default");
    assert(rec.get<int>("utf8_string").error().code == std::errc::invalid_argument);
    assert(rec.get<std::string>("map").error().code == std::errc::invalid_argument);
    assert(rec.get<bool>("uint16").error().code == std::errc::invalid_argument);
    assert(rec.get<float>("double").error().code == std::errc::invalid_argument);
    assert(rec.get<int>(std::string_view("uint16\0x", 8)).error().code == std::errc::invalid_argument);
    assert(rec.get<unsigned>("int32").error().code == std::errc::result_out_of_range);
    assert(rec.get<std::int16_t>("int32").error().code == std::errc::result_out_of_range);
    assert(rec.get<std::uint32_t>("uint64").error().code == std::errc::result_out_of_range);
    assert(rec.get<std::uint64_t>("uint128").error().code == std::errc::result_out_of_range);

    // Any path: the error of C, or the offset of the same value. The oddities of C are kept: "" and " 1" are indexes.
    const Raw rawDecoder(data / "MaxMind-DB-test-decoder.mmdb");
    int gai = 0, status = 0;
    MMDB_lookup_result_s rawHit = MMDB_lookup_string(&rawDecoder.db, "1.1.1.1", &gai, &status);
    const char* const words[] = {"",   "0",  "1",   "-1",   "3",    "-4",   " 1",   "1x",          "99999999999999999999",
                                 "array", "map", "mapX", "arrayX", "bytes", "Array", "utf8_stringX", "\xff"};
    for (const char* one : words)
        for (const char* two : words) {
            MMDB_entry_data_s d;
            const int c = MMDB_get_value(&rawHit.entry, &d, one, two, static_cast<const char*>(nullptr));
            const auto r = rec.get<Record>(one, two);
            assert(c == (r ? 0 : code(r.error())));
            if (!r)
                continue;
            assert(static_cast<std::uint32_t>(*r->type()) == d.type);
            assert(*r->size() == d.data_size || d.type < MMDB_DATA_TYPE_MAP || d.type > MMDB_DATA_TYPE_ARRAY);
        }
    assert(rec.get<int>("array", std::numeric_limits<std::uint64_t>::max()).error().code == errc::invalid_lookup_path);

    // --- Text that is no address -----------------------------------------------------------------
    using namespace std::string_view_literals;
    for (const std::string_view bad :
         {""sv, "1.2.3"sv, "::g"sv, "1.2.3.4\0"sv, "1.2.3.4\0.5"sv, "fe80::1%1"sv, "fe80::1%eth0"sv, "0x7f.1"sv,
          "010.0.0.1"sv, "::ffff:010.0.0.1"sv, "::1.2.3"sv, "1::2::3"sv, "12345::"sv, "1.2.3.256"sv, " 1.2.3.4"sv, "1.2.3.4 "sv, "localhost"sv, "example.com"sv, "1.2.3.4/24"sv,
          "[::1]"sv, ":"sv, "16909060"sv, "0000:0000:0000:0000:0000:0000:0000:0000:0000:0000:0000"sv}) {
        const auto r = db.lookup(bad);
        if (r || r.error().code != std::errc::invalid_argument)
            std::printf("not refused: \"%.*s\"\n", static_cast<int>(bad.size()), bad.data());
        assert(!r && r.error().code == std::errc::invalid_argument);
    }

    // --- Files that are no database --------------------------------------------------------------
    const fs::path tmp = fs::current_path() / "maxminddb_test_tmp";
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    assert(!compare(tmp / "missing.mmdb") && !compare(tmp) && !compare(fs::path()));
    assert(Database::open(tmp / "missing.mmdb").error().code == errc::file_open);
    write(tmp / "empty.mmdb", "");
    assert(!compare(tmp / "empty.mmdb") && Database::open(tmp / "empty.mmdb").error().code == errc::io);
    write(tmp / "text.mmdb", "just some text\n");
    assert(!compare(tmp / "text.mmdb") && Database::open(tmp / "text.mmdb").error().code == errc::invalid_metadata);
    assert(Database::open(fs::path(std::string("a\0b", 3))).error().code == std::errc::invalid_argument);

    // --- Files cut short and damaged: the same answers and errors as C ----------------------------
    int survived = 0, tried = 0;
    for (const char* name : {"MaxMind-DB-test-decoder.mmdb", "MaxMind-DB-test-mixed-24.mmdb", "MaxMind-DB-test-ipv4-28.mmdb"}) {
        const std::string good = read(data / name);
        assert(good.size() > 500);
        const fs::path file = tmp / "damaged.mmdb";
        for (std::size_t i = 0; i < 60; ++i, tried += 2) {
            write(file, good.substr(0, good.size() * i / 60));
            survived += compare(file);
            write(file, good.substr(0, good.size() - i)); // the metadata is at the end
            survived += compare(file);
        }
        for (std::size_t i = 0; i < 120; ++i, ++tried) {
            std::string bad = good;
            const std::size_t at = good.size() * i / 120;
            bad[at] = static_cast<char>(i % 3 == 0 ? 0xff : i % 3 == 1 ? 0 : bad[at] ^ 0x20);
            write(file, bad);
            survived += compare(file);
        }
    }
    std::printf("damaged files: %d of %d still open; only the wrapper refused %d nodes and %d values\n", survived, tried,
                counts.refusedNodes, counts.refusedData);
    assert(survived > 100 && survived < tried && counts.refusedNodes > 0 && counts.refusedData > 0);

    // --- Metadata without one of its keys: open() gives the same error as a missing path in a record --
    for (const char* key : {"node_count", "record_size", "ip_version", "database_type", "languages", "build_epoch",
                            "binary_format_major_version", "binary_format_minor_version", "description"}) {
        std::string bad = read(data / "MaxMind-DB-test-decoder.mmdb");
        bad[bad.rfind(key)] = 'X';
        write(tmp / "damaged.mmdb", bad);
        assert(!compare(tmp / "damaged.mmdb"));
        assert(Database::open(tmp / "damaged.mmdb").error().code == errc::lookup_path_does_not_match_data);
    }

    // --- Polish letters in the path; a Record and its views outlive the Database ------------------
    const fs::path polish = tmp / fs::path(L"za\u017c\u00f3\u0142\u0107.mmdb");
    fs::copy_file(data / "MaxMind-DB-test-decoder.mmdb", polish);
    assert(compare(polish));
    {
        std::optional<Record> kept;
        std::string_view view;
        {
            const auto local = maxminddb::orThrow(Database::open(polish));
            kept = local.lookup("::1.1.1.1")->record;
            view = *kept->get<std::string_view>("utf8_string");
        }
        assert(view == "unicode! \xe2\x98\xaf - \xe2\x99\xab" && *kept->get<int>("uint16") == 100);
    }

    // --- A new file moved over the open one: the old answers stay, the next open sees the new file --
    const fs::path live = tmp / "live.mmdb", next = tmp / "next.mmdb";
    fs::copy_file(data / "MaxMind-DB-test-decoder.mmdb", live);
    fs::copy_file(data / "MaxMind-DB-test-ipv4-24.mmdb", next);
    {
        const auto before = maxminddb::orThrow(Database::open(live));
#ifdef _WIN32 // cutting an open file is refused; on other systems reading it then ends in SIGBUS
        std::error_code cut;
        fs::resize_file(live, 100, cut);
        assert(cut);
#endif
        fs::rename(next, live);
        const auto after = maxminddb::orThrow(Database::open(live));
        assert(before.metadata().ipVersion == 6);
        assert(*before.lookup("1.1.1.1")->record->get<int>("uint16") == 100);
        assert(after.metadata().ipVersion == 4 && *after.lookup("1.1.1.1")->record->get<std::string>("ip") == "1.1.1.1");
    }

    // --- An IPv6 database without IPv4 networks: one answer for all of IPv4 ------------------------
    const auto noV4 = maxminddb::orThrow(Database::open(data / "MaxMind-DB-no-ipv4-search-tree.mmdb"));
    assert(noV4.lookup("1.1.1.1")->record && noV4.lookup("1.1.1.1")->prefixLength == 0);

    // --- IPv6 in an IPv4 database, bytes, sockaddr ------------------------------------------------
    const auto v4 = maxminddb::orThrow(Database::open(data / "MaxMind-DB-test-ipv4-24.mmdb"));
    assert(v4.lookup("::1").error().code == errc::ipv6_lookup_in_ipv4_database);
    assert(v4.lookup(std::array<std::uint8_t, 4>{1, 1, 1, 2})->prefixLength == v4.lookup("1.1.1.2")->prefixLength);
    assert(v4.lookup("1.1.1.2")->prefixLength == 31);
    sockaddr_in in4{};
    in4.sin_family = AF_INET;
    assert(inet_pton(AF_INET, "1.1.1.1", &in4.sin_addr) == 1);
    assert(db.lookup(reinterpret_cast<const sockaddr&>(in4))->prefixLength == hit.prefixLength);
    sockaddr_in6 in6{};
    in6.sin6_family = AF_INET6;
    assert(inet_pton(AF_INET6, "::1.1.1.1", &in6.sin6_addr) == 1);
    assert(db.lookup(reinterpret_cast<const sockaddr&>(in6))->prefixLength == 96 + hit.prefixLength);
    sockaddr other{};
    other.sa_family = AF_UNSPEC;
    assert(v4.lookup(other).error().code == errc::invalid_network_address);

    // --- Move and self-move -----------------------------------------------------------------------
    Database a = v4;
    Database b = std::move(a);
    assert(a.lookup("1.1.1.1").error().code == std::errc::invalid_argument && a.metadata().databaseType.empty());
    Database& self = b;
    b = std::move(self);
    assert(b.lookup("1.1.1.1")->record);

    Record from = rec;
    Record to = std::move(from);
    assert(from.get<int>("uint16").error().code == std::errc::invalid_argument);
    assert(from.get<Value>().error().code == std::errc::invalid_argument && !from.type() && !from.size());
    Record& same = to;
    to = std::move(same);
    assert(*to.get<int>("uint16") == 100 && *to.type() == maxminddb::Type::Map && *to.size() == 12);

    // --- orThrow ----------------------------------------------------------------------------------
    try {
        maxminddb::orThrow(Database::open(tmp / "missing.mmdb"));
        assert(!"no exception");
    } catch (const std::system_error& e) {
        assert(e.code() == errc::file_open);
        assert(std::string(e.what()).size() > std::string(MMDB_strerror(MMDB_FILE_OPEN_ERROR)).size()); // the reason
    }

    // --- Many threads, one Database ---------------------------------------------------------------
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&db] {
            for (int i = 0; i < 2000; ++i)
                assert(*db.lookup("1.1.1.1")->record->get<int>("map", "mapX", "arrayX", 2) == 9);
        });
    for (auto& t : threads)
        t.join();

    fs::remove_all(tmp);
    std::puts("ok");
}
