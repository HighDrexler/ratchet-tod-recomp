/* Offline test of racit_presence.h (Discord Rich Presence core) against a mock Discord, a named-pipe server.
 *
 *   clang-cl /std:c++20 /EHsc -I src/discord tools/discord_mock_test.cpp /Fe:discord_mock_test.exe
 *   discord_mock_test.exe
 *
 * Checks: silence without Discord; exact handshake; the update's fields; a change only after it was seen twice and not
 * before the minimum interval; the short title when Discord does not show our name; the next picture when a key is not
 * uploaded; a refused name; ping; Discord closing and coming back; the player's switch; a server that never answers.
 */
#define RACIT_DISCORD_TEST
#include "racit_presence.h"

static presence::Status g_next;
static bool g_on = true;
static presence::Status next_status() { return g_next; }
static bool is_on() { return g_on; }

struct Frame { unsigned op; std::string body; };
static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } else { printf("  ok:   " __VA_ARGS__); printf("\n"); } } while (0)

static const char kPipe[] = "\\\\.\\pipe\\tod-mock-discord-ipc-0";

static HANDLE make_server()
{
    return CreateNamedPipeA(kPipe, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr);
}

static bool srv_read(HANDLE h, Frame& f, DWORD ms)
{
    const ULONGLONG until = GetTickCount64() + ms;
    DWORD avail = 0;
    while (PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) && avail < 8) {
        if (GetTickCount64() >= until) return false;
        Sleep(10);
    }
    if (avail < 8) return false;
    unsigned hdr[2]; DWORD n;
    if (!ReadFile(h, hdr, 8, &n, nullptr)) return false;
    f.op = hdr[0]; f.body.assign(hdr[1], '\0');
    for (DWORD got = 0; got < hdr[1]; got += n) if (!ReadFile(h, &f.body[got], hdr[1] - got, &n, nullptr)) return false;
    return true;
}

static bool srv_write(HANDLE h, unsigned op, const std::string& j)
{
    std::string fr(8 + j.size(), '\0');
    unsigned len = (unsigned)j.size();
    memcpy(&fr[0], &op, 4); memcpy(&fr[4], &len, 4); memcpy(&fr[8], j.data(), j.size());
    DWORD n; return WriteFile(h, fr.data(), (DWORD)fr.size(), &n, nullptr) && n == fr.size();
}

static bool srv_accept(HANDLE h, DWORD ms)
{
    OVERLAPPED o = {}; o.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    BOOL ok = ConnectNamedPipe(h, &o);
    bool r = ok || GetLastError() == ERROR_PIPE_CONNECTED;
    if (!r && GetLastError() == ERROR_IO_PENDING) r = WaitForSingleObject(o.hEvent, ms) == WAIT_OBJECT_0;
    CloseHandle(o.hEvent);
    return r;
}

static bool has(const Frame& f, const char* s) { return f.body.find(s) != std::string::npos; }

/* Answer an update as the Discord app does: the activity it shows. `name` = the name it shows; img = it has the picture. */
static void answer(HANDLE s, const Frame& f, const char* name, bool img)
{
    const size_t a = f.body.find("\"nonce\":\"") + 9, b = f.body.find('"', a);
    srv_write(s, 1, "{\"cmd\":\"SET_ACTIVITY\",\"data\":{\"application_id\":\"1\",\"assets\":{\"large_text\":\"x\"" +
              std::string(img ? ",\"large_image\":\"1565056246049144886\"" : "") + "},\"name\":\"" + name +
              "\"},\"evt\":null,\"nonce\":\"" + f.body.substr(a, b - a) + "\"}");
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    _putenv_s("RACIT_DISCORD_PIPE", "\\\\.\\pipe\\tod-mock-discord-ipc-");
    g_next.place = "Metropolis, Kerwan"; g_next.doing = "Playing as Ratchet"; g_next.image = "tod_metropolis";
    g_next.badge = "ratchet"; g_next.badge_text = "Ratchet";
    presence::Config c = {};
    c.app_id = "123456789012345678"; c.title = "Ratchet & Clank Future: Tools of Destruction"; c.short_title = "Tools of Destruction";
    c.logo = "tod_logo"; c.button_label = "Repo"; c.button_url = "https://github.com/x/y"; c.enabled = is_on; c.status = next_status;
    const char* T = "Ratchet & Clank Future: Tools of Destruction";
    Frame f;

    printf("[1] no Discord\n");
    const ULONGLONG t0 = GetTickCount64();
    presence::start(c);
    CHECK(GetTickCount64() - t0 < 50, "start returns at once");
    Sleep(2000);

    printf("[2] Discord appears\n");
    HANDLE s = make_server();
    CHECK(srv_accept(s, 8000), "client connected");
    CHECK(srv_read(s, f, 3000) && f.op == 0 && f.body == "{\"v\":1,\"client_id\":\"123456789012345678\"}", "exact handshake");
    srv_write(s, 1, "{\"cmd\":\"DISPATCH\",\"data\":{\"v\":1},\"evt\":\"READY\",\"nonce\":null}");
    CHECK(srv_read(s, f, 3000) && f.op == 1, "update arrived");
    printf("      %s\n", f.body.c_str());
    CHECK(has(f, "\"name\":\"Ratchet & Clank Future: Tools of Destruction\""), "the game's name");
    CHECK(has(f, "\"details\":\"Metropolis, Kerwan\"") && has(f, "\"state\":\"Playing as Ratchet\""), "place and state");
    CHECK(has(f, "\"large_image\":\"tod_metropolis\",\"large_text\":\"Metropolis, Kerwan\",\"small_image\":\"ratchet\""), "pictures");
    CHECK(has(f, "\"timestamps\":{\"start\":") && has(f, "\"buttons\":[{\"label\":\"Repo\""), "time and button");
    answer(s, f, T, true);
    CHECK(!srv_read(s, f, 2200), "all shown: nothing more is sent");

    printf("[3] a picture that is not uploaded: alternative, the game's, logo\n");
    g_next.place = "Vela Sector"; g_next.image = "sector_vela"; g_next.image_alt = "space";
    CHECK(srv_read(s, f, 4000) && has(f, "\"large_image\":\"sector_vela\""), "the place's picture first");
    answer(s, f, T, false);
    CHECK(srv_read(s, f, 1000) && has(f, "\"large_image\":\"space\"") && has(f, "Vela Sector"), "then its alternative, at once");
    answer(s, f, T, false);
    CHECK(srv_read(s, f, 1000) && has(f, "\"large_image\":\"tod_logo\""), "then the game's");
    answer(s, f, T, false);
    CHECK(srv_read(s, f, 1000) && has(f, "\"large_image\":\"logo\""), "then logo");
    answer(s, f, T, false);
    CHECK(srv_read(s, f, 1000) && !has(f, "large_image"), "then none");
    answer(s, f, T, false);
    CHECK(!srv_read(s, f, 2200), "and it stops there");

    printf("[4] Discord shows the application's name instead of ours\n");
    g_next.place = "Planet Cobalia"; g_next.image = "tod_cobalia"; g_next.image_alt = nullptr;
    CHECK(srv_read(s, f, 4000) && has(f, "\"details\":\"Planet Cobalia\""), "update");
    answer(s, f, "RACiT", true);
    CHECK(srv_read(s, f, 1000) && has(f, "\"details\":\"Tools of Destruction: Planet Cobalia\""), "the short title goes in front");
    answer(s, f, "RACiT", true);
    CHECK(!srv_read(s, f, 2200), "and it stops there");

    printf("[5] an error: once more without the name, then no endless resending\n");
    g_next.place = "Rykan V";
    CHECK(srv_read(s, f, 4000) && has(f, "\"name\":"), "update");
    auto refuse = [&] { const size_t a = f.body.find("\"nonce\":\"") + 9, b = f.body.find('"', a);
        srv_write(s, 1, "{\"cmd\":\"SET_ACTIVITY\",\"data\":{\"code\":4000},\"evt\":\"ERROR\",\"nonce\":\"" + f.body.substr(a, b - a) + "\"}"); };
    refuse();
    CHECK(srv_read(s, f, 1000) && !has(f, "\"name\":") && has(f, "Tools of Destruction: Rykan V"), "without the name");
    refuse();
    CHECK(!srv_read(s, f, 2200), "and it stops there");

    printf("[6] a flicker is not sent; ping\n");
    g_next.doing = "Watching a cutscene"; Sleep(150); g_next.doing = "Playing as Ratchet";
    CHECK(!srv_read(s, f, 1800), "a state seen for a moment only");
    srv_write(s, 3, "{\"nonce\":\"abc\"}");
    CHECK(srv_read(s, f, 2000) && f.op == 4 && f.body == "{\"nonce\":\"abc\"}", "PONG with the same payload");

    printf("[7] Discord closes and comes back\n");
    srv_write(s, 2, "{\"code\":1000}"); Sleep(600); CloseHandle(s);
    s = make_server();
    CHECK(srv_accept(s, 8000) && srv_read(s, f, 3000) && f.op == 0, "new handshake");
    srv_write(s, 1, "{\"evt\":\"READY\"}");
    CHECK(srv_read(s, f, 3000) && has(f, "Rykan V") && has(f, "\"large_image\":\"tod_cobalia\""), "status sent again");

    printf("[8] the player's switch\n");
    g_on = false;
    CHECK(srv_read(s, f, 3000) && has(f, "SET_ACTIVITY") && !has(f, "\"activity\""), "off: the status is cleared");
    Sleep(400); CloseHandle(s);
    s = make_server();
    Sleep(1200);
    DWORD av;
    CHECK(!PeekNamedPipe(s, nullptr, 0, nullptr, &av, nullptr), "off: no connection");
    g_on = true;
    CHECK(srv_accept(s, 3000), "on: connects again");

    printf("[9] a server that never answers\n");
    srv_read(s, f, 3000);
    Sleep(1500);
    DWORD avail;
    CHECK(!PeekNamedPipe(s, nullptr, 0, nullptr, &avail, nullptr), "the client dropped it");
    CloseHandle(s);
    printf(g_fail ? "RESULT: %d FAILED\n" : "RESULT: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
