#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN // else <windows.h> brings the old winsock.h, which cannot live with winsock2.h
#include <windows.h>        // without NOMINMAX on purpose: its min/max macros must not break maxminddb.hpp
#endif
#include <maxminddb.hpp>

int main()
{
    const auto db = maxminddb::Database::open("there is no such file.mmdb");
    if (db)
        return db->lookup("1.1.1.1") ? 1 : 2; // never runs, but links inet_pton and the library
    return db.error().code == maxminddb::errc::file_open ? 0 : 3;
}
