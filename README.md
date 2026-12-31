<p align="center">
  <img width="700" src="docs/logo.svg" alt="libmaxminddb-cpp: ip location for modern C++">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-17%20%7C%2023-34d399?style=flat-square" alt="C++17 and C++23">
  <img src="https://img.shields.io/badge/libmaxminddb-1.14.1-38bdf8?style=flat-square" alt="libmaxminddb 1.14.1">
  <img src="https://img.shields.io/badge/wrapper-one%20header-0ea5e9?style=flat-square" alt="the wrapper is one header">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-3fb950?style=flat-square" alt="MIT license"></a>
</p>

<p align="center">
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-api">API</a> ·
  <a href="#-errors">Errors</a> ·
  <a href="#-differences-from-the-c-api">Differences from C</a>
</p>

<h1></h1>

<img align="right" width="50%" src="docs/typed.svg" alt="The same job: 22 lines in C, 7 with libmaxminddb-cpp">

**The libmaxminddb you know, without the pain of C.**

A small C++17/C++23 wrapper for [libmaxminddb](https://github.com/maxmind/libmaxminddb) 1.14.1, the C library that looks up IP addresses in MaxMind DB files (GeoIP2, GeoLite2): country, city, network, provider.

- **Easy:** a value by its path: `get<std::string_view>("country", "iso_code")`.
- **Safe:** the file closes itself when nobody uses it, and no address goes to DNS.
- **Clear:** errors are values (`std::expected`), or exceptions with `maxminddb::orThrow`.
- **Small:** one header, C++17 or C++23.
- **Tested:** against the C library on all test databases of MaxMind, good and broken.

<br clear="right">

## 🚀 Quick start

### Step 1. Add it to your project

<details>
<summary><b>As a subfolder</b></summary>
<br>

```cmake
add_subdirectory(libmaxminddb-cpp)
target_link_libraries(my_app PRIVATE libmaxminddb_cpp::libmaxminddb_cpp)
```

</details>

<details>
<summary><b>As an installed package</b></summary>
<br>

First `cmake --install build --prefix <folder>`, then:

```cmake
find_package(libmaxminddb_cpp CONFIG REQUIRED) # with -DCMAKE_PREFIX_PATH=<folder>
target_link_libraries(my_app PRIVATE libmaxminddb_cpp::libmaxminddb_cpp)
```

The install puts `maxminddb.h`, the library and the two C++17 headers in `libmaxminddb_cpp` subfolders, so it does not overwrite the files of a system libmaxminddb.

</details>

### Step 2. Use it

```cpp
#include <maxminddb.hpp>
#include <iostream>

int main(int argc, char** argv)
{
    if (argc != 3)
        return 2; // program GeoLite2-City.mmdb 81.2.69.160

    const auto db = maxminddb::Database::open(argv[1]);
    if (!db) {
        std::cerr << db.error().message << '\n';
        return 1;
    }
    const auto hit = db->lookup(argv[2]);
    if (!hit) { // e.g. "1.2.3" is not an address
        std::cerr << hit.error().message << '\n';
        return 1;
    }
    if (!hit->record) { // this is not an error
        std::cout << "the address is not in the database\n";
        return 0;
    }
    const maxminddb::Record& record = *hit->record;
    std::cout << record.get<std::string_view>("country", "iso_code").value_or("??") << ", "
              << record.get<std::string_view>("city", "names", "en").value_or("?") << ", "
              << record.get<double>("location", "latitude").value_or(0) << ", network /" << hit->prefixLength << '\n';
}
```

A whole record as a tree of normal types, here with exceptions (`maxminddb::orThrow` throws `std::system_error`):

```cpp
void print(const maxminddb::Value& value, int indent = 0)
{
    const std::string pad(static_cast<std::size_t>(indent), ' ');
    if (auto* map = value.as<maxminddb::Value::Map>()) {
        for (const auto& [key, inner] : *map) {
            std::cout << pad << key << ":\n";
            print(inner, indent + 2);
        }
    } else if (auto* array = value.as<maxminddb::Value::Array>()) {
        for (const auto& item : *array)
            print(item, indent + 2);
    } else if (auto* text = value.as<std::string>()) {
        std::cout << pad << *text << '\n';
    } else {
        std::cout << pad << "(type number " << value.data.index() << ")\n"; // the rest with std::visit on value.data
    }
}

void printAll(const std::filesystem::path& file, std::string_view address)
{
    const auto db = maxminddb::orThrow(maxminddb::Database::open(file));
    if (const auto hit = maxminddb::orThrow(db.lookup(address)); hit.record)
        print(maxminddb::orThrow(hit.record->get<maxminddb::Value>()));
}
```

## 🗺️ Where to get a database

The database is not in this repository and not in the package. GeoLite2 (City, Country, ASN) is free after you create an account at [maxmind.com](https://dev.maxmind.com/geoip/geolite2-free-geolocation-data), but it has its own license: read what is allowed before you add the file to your program. The MaxMind program [geoipupdate](https://github.com/maxmind/geoipupdate) downloads and updates it. To try things out, the small test databases from [MaxMind-DB](https://github.com/maxmind/MaxMind-DB/tree/main/test-data) are enough. The tests of this repository use them too.

## 📖 API

| Call | What it does |
|---|---|
| `Database::open(path)` | Opens a file (`MMDB_open`); `path` is a `std::filesystem::path`. |
| `Database::lookup(address)` | Looks up an address and returns a `Lookup`. `address` is text (`"1.2.3.4"`, `"2001:db8::1"`), bytes in network order (`std::array<std::uint8_t, 4>` or `16`) or a `const sockaddr&`. |
| `Database::metadata()` | `Metadata`: the type of the database, languages, descriptions, the build date, the IP version, the number of nodes. |
| `Lookup::record` | `std::optional<Record>`; empty when the address is not in the database. |
| `Lookup::prefixLength` | The length of the prefix of the network that the answer is about, also when the address is not in the database. |
| `Record::get<T>(key, index, ...)` | One value from a path. Without a path: the whole record. |
| `Record::type()`, `Record::size()` | The type of the value (`maxminddb::Type`) and the number of elements of a map or an array, or of bytes of a text or `Bytes`. |
| `Value` | A copy of a value with everything in it: a `std::variant` in the field `data`, `as<T>()` and `find(key)`. |
| `maxminddb::Result<T>` | `maxminddb::expected<T, maxminddb::Error>` |
| `maxminddb::expected`, `maxminddb::span` | `std::expected` and `std::span` when the standard library has them (C++23, C++20); in C++17 `tl::expected` and `nonstd::span` (span-lite) with almost the same interface. |
| `maxminddb::orThrow(result)` | Returns the value or throws `std::system_error` with the same code. |

<details>
<summary><b>Good to know: types, numbers, missing values, threads</b></summary>
<br>

- `T` in `get<T>` is `std::string_view`, `std::string`, an integer up to 64 bits, `Uint128`, `double`, `float`, `bool`, `span<const std::uint8_t>`, `Bytes`, `Record` (a map or an array to read further) or `Value`.
- Integers are converted for you if the value fits (if not, `std::errc::result_out_of_range`), and `float` to `double`. Nothing more: `get<int>` on a text is an error, not zero.
- An array index counts from 0, and a negative one from the end: `get<std::string>("subdivisions", -1, "iso_code")`.
- No value at a path is the error `lookup_path_does_not_match_data`, so `.value_or("??")` works. Be careful: `value_or` also hides other errors, e.g. a wrong type.
- Many threads can read from one `Database` at the same time. A copy of a `Database` is the same open file.

</details>

## ⏳ How long data lives

- A `Record` keeps the file open, so it can live longer than the `Database`. `Value`, `std::string` and `Bytes` are copies.
- `std::string_view` and `span` point directly to the file in memory. They are valid as long as at least one `Database` or `Record` object of this file lives. Do not keep them longer, take a `std::string` then.

## 🔄 Updating the database

The file is mapped to memory, so you must not change it in place. Save the new database next to it, in the same folder, move it to the old name (`std::filesystem::rename`) and open it again. The old `Database` reads the old file until you close it. The test does this on Windows 10 (NTFS).

| What happens to the open file | Windows | Linux and others |
|---|---|---|
| a new file moved to its place | works, the old database still answers | the same according to POSIX (not checked) |
| cutting it, copying a new file over the old one | the system refuses | **reading ends the program with the signal `SIGBUS`** (not checked) |
| overwriting bytes without cutting | the system allows it; answers can be nonsense or an error | the same |

## 🌐 Addresses

- Nothing goes to DNS. The text is read by `inet_pton`, which knows only full numeric addresses, and not by `getaddrinfo`, which `MMDB_lookup_string` uses. `"localhost"` is `std::errc::invalid_argument`.
- Also rejected are texts that different systems read in different ways: `"1.2.3"`, `"0x7f.1"`, `"010.0.0.1"`, and a zone (`"fe80::1%eth0"`), spaces, a port and a mask.
- The `prefixLength` of an IPv4 address is always 0–32. In an IPv6 database C gives 96 more for it. 0 also means an IPv6 database without separate IPv4 networks, where one answer covers all of IPv4.
- For the library `"::ffff:1.2.3.4"` is an IPv6 address: in an IPv4 database it ends with an error, and in an IPv6 database the result depends on whether the database has these addresses.

## 🚨 Errors

`result.error()` is `maxminddb::Error { std::error_code code; std::string message; }`. `code` has the value of the `MMDB_*` code and the category `maxminddb::category()` with the name `"libmaxminddb"`, and the text comes from `MMDB_strerror`. When a file does not open, `message` has the reason from the system at the end (on Windows in the language and encoding of the system).

| Code | When |
|---|---|
| `errc::file_open` | there is no file or you cannot read it; on Windows also a folder |
| `errc::io` | an empty file; on Linux also a folder |
| `errc::invalid_metadata` | this is not a MaxMind DB file, or it is cut or damaged |
| `errc::unknown_database_format` | an unknown version of the format |
| `errc::corrupt_search_tree`, `errc::invalid_data` | a damaged file |
| `errc::decoder_limit` | a value deeper than 512 levels, over 65536 elements or over 2 MiB of text |
| `errc::lookup_path_does_not_match_data` | the record has nothing at this path; from `open`: the metadata of the file has no key, e.g. `build_epoch` |
| `errc::invalid_lookup_path` | an array index that does not fit in `long` |
| `errc::ipv6_lookup_in_ipv4_database` | an IPv6 address in a database that has only IPv4 |
| `errc::invalid_network_address` | a `sockaddr` of a family other than IPv4 and IPv6 |
| `errc::out_of_memory` | the C library did not get memory |
| `std::errc::invalid_argument` | a text that is not an address; a value of another type than `T`; a NUL character in the path; an object after a move |
| `std::errc::result_out_of_range` | the number does not fit in `T` |

## 🔍 Differences from the C API

The test compares the wrapper with raw C on all test databases of MaxMind (good ones and ones broken on purpose), on cut files and files with changed bytes: error codes, prefixes, metadata and whole records. The differences are there on purpose:

<details>
<summary><b>Show all 6 differences</b></summary>
<br>

1. **An IPv4 prefix in an IPv6 database** is 0–32, not 96–128.
2. **The text of an address** must be a full numeric address (see [Addresses](#-addresses)).
3. **A value outside the file.** In a damaged tree C reports "found" with an offset outside the data. The wrapper returns `corrupt_search_tree`.
4. **An unknown type, and a map key that is not text.** C returns them without an error. The wrapper returns `invalid_data`.
5. **A build date that does not fit in `std::chrono::system_clock`** (with libstdc++ after the year 2262): `open` returns `invalid_metadata`.
6. **A NUL in the path of the file, in a key or in an address** is an error. C would take the text before it.

</details>

## 🔧 For developers

<details>
<summary><b>Build and test</b></summary>
<br>

You need CMake 3.24 or newer and a compiler with C++17 or newer. CMake downloads libmaxminddb with FetchContent (git, the release tag from the first `GIT_TAG` in `CMakeLists.txt`) and builds only the static library. It downloads the test databases (a submodule of libmaxminddb) only when you build this repository itself. It also downloads two headers that replace missing types in C++17: [tl::expected](https://github.com/TartanLlama/expected) v1.3.1 and [span-lite](https://github.com/martinmoene/span-lite) v0.11.0. C++23 does not use them.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release --output-on-failure
```

</details>

## 🪟 Windows

- `maxminddb.h` includes `<winsock2.h>`. If you include `<windows.h>` earlier, define `WIN32_LEAN_AND_MEAN` before it; if not, the compilation stops at an `#error` with this advice. The header defines `NOMINMAX` itself.
- `MMDB_open` calls `WSAStartup` for you, and closing the database calls `WSACleanup`. Linking `ws2_32` is in the package.
- A path with letters outside ASCII works, but a `std::filesystem::path` made from a `char*` reads the text in the code page of the system. For UTF-8 use `std::filesystem::u8path` (in C++20: a literal `u8"..."`) or a literal `L"..."`.

<details>
<summary><b>CI</b></summary>
<br>

- **CI** (`.github/workflows/ci.yml`) builds the project and runs the tests on every push to `main` and every PR: GCC and Clang on Ubuntu, MSVC on Windows, in Debug and Release (C++23), GCC in C++17, and GCC with ASan and UBSan (leaks, double free, access outside a buffer, undefined behavior). After the tests it installs the package and builds `test/consumer` with `find_package`, like another project would.
- **Upstream** (`.github/workflows/upstream.yml`) checks every Monday if there is a newer libmaxminddb release tag. If yes, it updates the first `GIT_TAG`, builds, runs the tests and opens an issue `Upstream <tag>: tests passed/failed` with the result and a ready change for `CMakeLists.txt` (one issue for each release). You can also start it by hand (Actions → Upstream → Run workflow).

</details>

## 🚧 Limits

- Not supported: writing databases, printing a record (`MMDB_dump_entry_data_list`), raw nodes of the tree (`MMDB_read_node`) and going through all networks.
- The file is always mapped to memory; you cannot open a database from a buffer, because the C API does not have this.
- `Value` and the texts are normal containers: when there is no memory, they throw `std::bad_alloc`.

## 📄 License

libmaxminddb uses the Apache 2.0 license and is linked statically here: when you distribute your program, add the text of this license and the `NOTICE` file from the libmaxminddb source. The wrapper itself uses the MIT license (file `LICENSE`). The two C++17 headers installed with the package have their own licenses: tl::expected CC0, span-lite Boost Software License 1.0. The MaxMind databases have separate licenses.

---

🤖 AI model used: Claude Opus 5.6 eXtra
