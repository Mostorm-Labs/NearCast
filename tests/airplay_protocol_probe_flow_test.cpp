#include "airplay_protocol_test_client.h"
#include <sddl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <regex>
#include <sstream>

using namespace airplay_test;
namespace {
std::string read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
struct PrivateDirectory {
    std::filesystem::path path;
    PrivateDirectory() {
        path = std::filesystem::temp_directory_path() /
            ("nearcast-probe-flow-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
        HANDLE token{}; DWORD length{};
        require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token), "operator token");
        GetTokenInformation(token, TokenUser, nullptr, 0, &length);
        std::vector<unsigned char> user(length);
        const bool gotUser = GetTokenInformation(token, TokenUser, user.data(), length, &length) != 0;
        CloseHandle(token); require(gotUser, "operator SID");
        LPWSTR sid{};
        require(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid), "operator SID string");
        const std::wstring sddl = L"D:P(A;OICI;FA;;;" + std::wstring(sid) + L")";
        LocalFree(sid);
        PSECURITY_DESCRIPTOR descriptor{};
        require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr), "private DACL");
        SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
        const bool made = CreateDirectoryW(path.c_str(), &security) != 0;
        LocalFree(descriptor); require(made, "new operator-only fixture directory");
    }
    ~PrivateDirectory() {
        // Only these exact owned files; no recursive deletion or broad glob.
        std::error_code ignored;
        for (const auto* name : {"receiver.pem", "passwords.txt", "trace.jsonl", "stderr.txt", "registrations.tsv", "registry.bin"})
            std::filesystem::remove(path / name, ignored);
        std::filesystem::remove(path, ignored);
    }
};
struct Environment {
    std::string key, previous;
    Environment(const char* name, const std::string& value) : key(name) {
        const auto size = GetEnvironmentVariableA(name, nullptr, 0);
        if (size) { std::vector<char> buffer(size); GetEnvironmentVariableA(name, buffer.data(), size); previous = buffer.data(); }
        require(SetEnvironmentVariableA(name, value.c_str()), "set child test environment");
    }
    ~Environment() { SetEnvironmentVariableA(key.c_str(), previous.empty() ? nullptr : previous.c_str()); }
};
std::wstring quoted(const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; }
struct Child {
    HANDLE process{};
    Child(const std::filesystem::path& exe, const std::filesystem::path& dir, bool unified = false, bool mixed = false, const std::wstring& audioArgs = L"",bool untilClosed=false) {
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        auto out = CreateFileW((dir / "trace.jsonl").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        auto err = CreateFileW((dir / "stderr.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        auto input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        require(out != INVALID_HANDLE_VALUE && err != INVALID_HANDLE_VALUE && input != INVALID_HANDLE_VALUE, "child stdio");
        STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = out; startup.hStdError = err; startup.hStdInput = input;
        auto command = quoted(exe) + L" --run --name \"probe-flow-fixture\" --capacity " + (mixed ? L"4" : (unified ? L"2" : L"4")) + (untilClosed?L" --until-closed":L" --seconds 16") + L" --key-file " + quoted(dir / "receiver.pem");
        if (!mixed) command += L" --airplay-password --password-file " + quoted(dir / "passwords.txt");
        if (unified) command += untilClosed?L" --synthetic-output --layout-mode auto-fit --controls webview":L" --synthetic-output --layout-mode auto-fit --controls none";
        if (mixed) command += L" --with-hid";
        if (mixed) command += audioArgs.empty()?L" --audio-control-mode manual --audio-mix-mode mix":audioArgs;
        PROCESS_INFORMATION info{};
        const bool created = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info) != 0;
        CloseHandle(out); CloseHandle(err); CloseHandle(input);
        require(created, "launch actual probe executable"); process = info.hProcess; CloseHandle(info.hThread);
    }
    ~Child() {
        if (process) {
            // This exact child handle only, including on an expected RED failure.
            if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) { TerminateProcess(process, 99); WaitForSingleObject(process, 4000); }
            CloseHandle(process);
        }
    }
    bool alive() const { return WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }
    DWORD exitCode(unsigned ms = 20000) const {
        require(WaitForSingleObject(process, ms) == WAIT_OBJECT_0, "bounded probe must exit");
        DWORD code{}; require(GetExitCodeProcess(process, &code), "probe exit status"); return code;
    }
};
struct Registration { std::string name; unsigned port{}; std::map<std::string, std::string> txt; };
std::map<std::string, Registration> registrations(const std::filesystem::path& path) {
    std::map<std::string, Registration> result;
    std::istringstream rows(read(path)); std::string row;
    while (std::getline(rows, row)) {
        std::istringstream fields(row); std::string type, name, port, hex;
        if (!std::getline(fields, type, '\t') || !std::getline(fields, name, '\t') ||
            !std::getline(fields, port, '\t') || !std::getline(fields, hex)) continue;
        std::string bytes;
        require(hex.size() % 2 == 0, "complete registration TXT capture");
        for (size_t i = 0; i < hex.size(); i += 2) bytes += static_cast<char>(std::stoul(hex.substr(i, 2), nullptr, 16));
        Registration entry{name, static_cast<unsigned>(std::stoul(port)), {}};
        for (size_t i = 0; i < bytes.size();) {
            const auto length = static_cast<unsigned char>(bytes[i++]);
            require(i + length <= bytes.size(), "valid real Bonjour TXT wire lengths");
            const auto field = bytes.substr(i, length); i += length;
            const auto equal = field.find('=');
            require(equal != std::string::npos, "TXT value entry");
            entry.txt.emplace(field.substr(0, equal), field.substr(equal + 1));
        }
        result.emplace(type, std::move(entry));
    }
    return result;
}
struct Displayed { std::string attempt, challenge, code; };
Displayed display(const std::filesystem::path& path) {
    const auto text = read(path); std::smatch match;
    if (!std::regex_search(text, match, std::regex(R"(Authentication attempt (\d+) / challenge (\d+) : (\d{4}))"))) return {};
    return {match[1], match[2], match[3]};
}
std::string field(const std::string& line, const char* key) {
    std::smatch match;
    if (!std::regex_search(line, match, std::regex(std::string("\"") + key + R"field("\s*:\s*(?:"([^"]*)"|([a-z0-9]+)))field"))) return {};
    return match[1].matched ? match[1].str() : match[2].str();
}
std::vector<std::string> controls(const std::filesystem::path& trace, const char* stage,
                                  const char* method, const char* path, unsigned status) {
    std::vector<std::string> result; std::istringstream lines(read(trace)); std::string line;
    while (std::getline(lines, line)) {
        if (field(line, "event") == "protocol-control" && field(line, "stage") == stage &&
            field(line, "method") == method && field(line, "pathClass") == path &&
            field(line, "status") == std::to_string(status)) result.push_back(line);
    }
    return result;
}
void verify(const std::filesystem::path& exe, const std::filesystem::path& dll, bool unified) {
    PrivateDirectory temp;
    Environment library("NEARCAST_DNSSD_DLL", dll.string());
    Environment capture("NEARCAST_TEST_DNSSD_RECORD_FILE", (temp.path / "registrations.tsv").string());
    // Cold registry creation belongs to media bootstrap, not the existing 4s protocol oracle.
    std::unique_ptr<Environment> registry, registryAlias;
    if (unified) {
        registry = std::make_unique<Environment>("GST_REGISTRY_1_0", (temp.path / "registry.bin").string());
        registryAlias = std::make_unique<Environment>("GST_REGISTRY", (temp.path / "registry.bin").string());
    }
    const auto trace = temp.path / "trace.jsonl", codes = temp.path / "passwords.txt";
    {
        Child child(exe, temp.path, unified); unsigned short port{};
        try {
        if (unified) {
            const auto start = std::chrono::steady_clock::now();
            const auto deadline = start + std::chrono::seconds(20);
            bool bootstrapped = false;
            do {
                require(child.alive(), "integrated child must survive cold GStreamer bootstrap");
                bootstrapped = read(trace).find("\"stage\":\"protocol-start\"") != std::string::npos;
                if (bootstrapped) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            } while (std::chrono::steady_clock::now() < deadline);
            require(bootstrapped, "cold GStreamer bootstrap must finish within its separate 20s budget");
            std::cout << "cold Unified bootstrap ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count() << '\n';
        }
        waitFor([&] {
            require(child.alive(), "probe must start with test-only registration and real TXT codec");
            const auto text = read(trace); const auto at = text.find("\"port\":");
            if (at != std::string::npos) port = static_cast<unsigned short>(std::stoul(text.substr(at + 7)));
            return port != 0;
        }, "actual probe emits its real listener port"); }
        catch (...) {
            // No client request/authentication has started: retain only public startup diagnostics.
            std::cerr << "entry startup trace: " << read(trace) << "\nentry startup stderr: "
                      << read(temp.path / "stderr.txt") << '\n';
            throw;
        }
        if (unified) {
            require(read(trace).find("\"outputOwner\":\"UnifiedPresentation\"") != std::string::npos,
                    "actual integrated entry owns Unified output, not metadata-only probe");
            require(read(trace).find("\"contentAdaptation\":\"auto-fit\"") != std::string::npos,
                    "actual integrated entry must apply the explicit layout category");
            waitFor([&] { return read(trace).find("\"event\":\"unified-sample\"") != std::string::npos; },
                    "integrated entry starts its actual shared runtime");
            require(read(trace).find("\"capacity\":2,\"transportBudget\":10") != std::string::npos &&
                    read(trace).find("\"presentationCapacity\":2") != std::string::npos,
                    "direct capacity two must configure both protocol budget and actual shared runtime");
        }
        const auto records = registrations(temp.path / "registrations.tsv");
        require(records.size() == 2 && records.at("_airplay._tcp").port == port && records.at("_raop._tcp").port == port,
                "one receiver name has consistent RAOP/AirPlay registration endpoints");
        const auto& airplay = records.at("_airplay._tcp").txt;
        const auto& raop = records.at("_raop._tcp").txt;
        require(airplay.at("pw") == "false" && raop.at("pw") == "false" && raop.at("sf") == "0x4",
                "random-per-casting discovery must not preannounce a fixed-password prompt");
        const auto advertisedFeatures = std::stoull(airplay.at("features"), nullptr, 16);
        require(advertisedFeatures == std::stoull(raop.at("ft"), nullptr, 16),
                "both registration types describe the same handshake capability");
        require(read(codes).find("No password pending.") != std::string::npos, "startup does not invent a shared pre-generated code");
        TimingPeer timing(17000);
        Client a(port); a.timingPort = timing.port;
        auto info = a.request("GET", "/info"); require(info.status == 200, "advertised probe serves actual discovery metadata");
        waitFor([&] { return !controls(trace, "response", "GET", "info", 200).empty(); },
                "actual probe must expose sanitized ingress/response metadata before authentication");
        const auto infoEvent = controls(trace, "response", "GET", "info", 200).front();
        const auto firstConnection = field(infoEvent, "connectionId");
        require(!firstConnection.empty() && firstConnection != "0" && field(infoEvent, "requestNumber") == "1",
                "opaque control connection and local request numbers, not media identity");
        const auto ingress = controls(trace, "request", "GET", "info", 0);
        require(ingress.size() == 1 && field(ingress[0], "connectionId") == firstConnection &&
                field(ingress[0], "requestNumber") == "1", "request and response correlate before any authentication");
        require(a.request("GET", "/info", {}, {}, "RTSP/1.0", false).status == 501, "diagnostics preserve missing-CSeq rejection");
        require(a.request("GET", "/info", {}, {}, "HTTP/1.1").status == 501, "diagnostics preserve HTTP rejection");
        waitFor([&] { return controls(trace, "response", "GET", "info", 501).size() == 2; }, "both early rejection paths are observable");
        const auto rejections = controls(trace, "response", "GET", "info", 501);
        require(field(rejections[0], "cseqPresent") == "false" && field(rejections[0], "protocol") == "RTSP/1.0" &&
                field(rejections[1], "cseqPresent") == "true" && field(rejections[1], "protocol") == "HTTP/1.1",
                "protocol/CSeq are classified before rejection, never raw header values");
        require(a.request("POST", "/PRIVATE-PATH-CANARY?secret=not-for-logs", "PRIVATE-BODY-CANARY",
                "Authorization: PRIVATE-AUTH-CANARY\r\nX-Private: PRIVATE-HEADER-CANARY\r\n").status == 200,
                "unknown request response remains unchanged by observation");
        waitFor([&] { return !controls(trace, "response", "POST", "other", 200).empty(); }, "unknown path is classified, not copied");
        plist_t node{}; plist_from_bin(info.body.data(), static_cast<uint32_t>(info.body.size()), &node);
        uint64_t features{}; plist_get_uint_val(plist_dict_get_item(node, "features"), &features); plist_free(node);
        require(features == advertisedFeatures, "GET /info agrees with advertised pairing profile");
        require(a.setup("unverified").status == 470 && display(codes).code.empty(), "discovery flag never bypasses verified-peer authentication");
        waitFor([&] { return !controls(trace, "response", "SETUP", "stream", 470).empty(); }, "unverified SETUP is visible before password generation");
        require(field(controls(trace, "response", "SETUP", "stream", 470)[0], "peerVerified") == "false",
                "470 has no completed verified-peer identity");
        // Follow the advertised capability, rather than unconditionally fixing
        // the handshake in the fixture. A sender skipping unsupported pairing
        // reproduces the observed fp-setup -> SETUP 470 before code generation.
        if (advertisedFeatures & (1ULL << 27)) a.verify(false, "probe-flow-sender-A");
        a.fairplay();
        const auto challenge = a.setup("same-name");
        require(challenge.status == 401,
                "discovery-guided handshake must reach private random-code challenge (401), not pre-password rejection (470)");
        waitFor([&] { return !display(codes).code.empty(); }, "actual main loop writes the generated private password");
        const auto first = display(codes);
        const auto challenges = controls(trace, "response", "SETUP", "stream", 401);
        require(!challenges.empty() && field(challenges[0], "peerVerified") == "true" &&
                field(challenges[0], "passwordAuthenticated") == "false", "401 follows pair verification but precedes password success");
        a.socket.close();
        Client again(port); again.timingPort = timing.port; again.verify(false, "probe-flow-sender-A"); again.fairplay();
        auto fresh = again.setup("same-name"); require(fresh.status == 401, "reconnected transport needs fresh nonce");
        auto pending = display(codes);
        require(pending.attempt == first.attempt && pending.challenge == first.challenge && pending.code == first.code,
                "private file preserves pending code across verified-peer control reconnect");
        auto replay = again.setup("same-name", Client::digest(Client::nonce(challenge), first.code.c_str()));
        require(replay.status == 401, "old transport Authorization cannot authenticate");
        auto wrong = again.setup("same-name", "Digest malformed"); require(wrong.status == 401, "wrong input remains unauthorized");
        require(again.setup("same-name", Client::digest(Client::nonce(wrong), pending.code.c_str())).status == 200,
                "the actual displayed code, not a fixture-injected code, authenticates");
        waitFor([&] { return display(codes).code.empty(); }, "consumed code is removed from actual display file");
        require(again.request("TEARDOWN", "/stream", binary(plist_new_dict())).status == 200, "end casting without restarting probe");
        auto next = again.setup("next-casting"); require(next.status == 401, "next casting still requires a fresh challenge");
        waitFor([&] { return !display(codes).code.empty(); }, "new casting displays new authentication attempt");
        pending = display(codes);
        require(pending.attempt != first.attempt && pending.challenge != first.challenge, "fresh handles even if random digits happen to repeat");
        require(again.setup("next-casting", Client::digest(Client::nonce(next), pending.code.c_str())).status == 200,
                "new displayed code authenticates another casting");
        waitFor([&] { return display(codes).code.empty(); }, "new consumed password clears");
        require(child.exitCode() == 0, "actual probe finishes within its bounded duration");
        require(read(trace).find("\"event\":\"finished\"") != std::string::npos && display(codes).code.empty(), "graceful exit clears private display");
        const auto opened = controls(trace, "opened", "none", "none", 0);
        const auto closed = controls(trace, "closed", "none", "none", 0);
        require(opened.size() == 2 && closed.size() == 2 && field(opened[0], "connectionId") == firstConnection &&
                field(opened[1], "connectionId") != firstConnection, "control reconnect gets a new opaque connection ID");
        for (const auto& open : opened) require(std::count_if(closed.begin(), closed.end(), [&](const auto& row) {
            return field(row, "connectionId") == field(open, "connectionId");
        }) == 1, "each accepted transport has exactly one close diagnostic");
        const auto authenticated = controls(trace, "response", "SETUP", "stream", 200);
        require(!authenticated.empty() && field(authenticated[0], "authorizationPresent") == "true" &&
                field(authenticated[0], "passwordAuthenticated") == "true", "successful Digest transition is visible without its Authorization value");
        const auto output = read(trace) + read(temp.path / "stderr.txt");
        for (const auto* forbidden : {"PRIVATE-PATH-CANARY", "PRIVATE-BODY-CANARY", "PRIVATE-AUTH-CANARY", "PRIVATE-HEADER-CANARY",
                                     "Authorization:", "verifiedPeerKey", "BEGIN PRIVATE KEY", "event-overflow"})
            require(output.find(forbidden) == std::string::npos, "probe output must contain only sanitized metadata, with no unnoticed event loss");
        std::string peerHex; constexpr char hex[] = "0123456789abcdef";
        for (auto b : a.publicKey) { peerHex += hex[b >> 4]; peerHex += hex[b & 15]; }
        require(output.find(peerHex) == std::string::npos, "even raw public peer-key hex stays out of probe diagnostics");
    }
    // The existing display is deliberately forbidden: fail before any LAN registration.
    const auto bytesBefore = std::filesystem::file_size(temp.path / "registrations.tsv");
    {
        Child rejected(exe, temp.path, unified);
        require(rejected.exitCode(4000) != 0, "existing/non-new password display fails closed at startup");
        require(std::filesystem::file_size(temp.path / "registrations.tsv") == bytesBefore, "display startup failure publishes no service");
    }
    std::cout << "real probe discovery / crypto / private-display lifecycle passed; no LAN publication or secret logging\n";
}
void verifyUntilClosed(const std::filesystem::path& exe,const std::filesystem::path& dll){
    PrivateDirectory temp;Environment library("NEARCAST_DNSSD_DLL",dll.string());
    Environment capture("NEARCAST_TEST_DNSSD_RECORD_FILE",(temp.path/"registrations.tsv").string());
    Child child(exe,temp.path,true,false,L"",true);const auto trace=temp.path/"trace.jsonl";
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(25);bool started=false;
    while(std::chrono::steady_clock::now()<deadline){
        require(child.alive(),"explicit until-closed receiver must start instead of rejecting the mode");
        const auto output=read(trace);started=output.find("\"untilClosed\":true")!=std::string::npos&&output.find("\"maxSeconds\":0")!=std::string::npos;
        if(started)break;std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    require(started,"actual until-closed startup publishes no timer deadline");
    struct WindowSearch {DWORD process;HWND window=nullptr;} search{GetProcessId(child.process)};
    EnumWindows(+[](HWND hwnd,LPARAM value)->BOOL{auto& found=*reinterpret_cast<WindowSearch*>(value);DWORD process{};GetWindowThreadProcessId(hwnd,&process);
        wchar_t cls[128]{};GetClassNameW(hwnd,cls,128);if(process==found.process&&!GetWindow(hwnd,GW_OWNER)&&wcscmp(cls,L"NearCastUnifiedPresentationHost")==0){found.window=hwnd;return FALSE;}return TRUE;},reinterpret_cast<LPARAM>(&search));
    require(search.window!=nullptr&&child.alive(),"unbounded entry owns its normal closeable presentation window");
    // This is the exact fixture-owned window, not a user's application.
    SendMessageW(search.window,WM_COMMAND,0xC002,0); // PresentationExitCommand: explicit exit, not hide.
    require(child.exitCode()==0,"explicit exit performs normal unbounded-mode shutdown");
    const auto output=read(trace);
    require(output.find("\"reason\":\"interrupted\"")!=std::string::npos&&output.find("\"controlsSealed\":true")!=std::string::npos,"operator close seals UI and reports operator interruption, not time-limit");
    require(output.find("\"event\":\"finished\"")!=std::string::npos,"unbounded entry finishes owned cleanup normally");
}
void verifyMixed(const std::filesystem::path& exe, const std::filesystem::path& dll) {
    PrivateDirectory temp;
    Environment library("NEARCAST_DNSSD_DLL", dll.string());
    Environment capture("NEARCAST_TEST_DNSSD_RECORD_FILE", (temp.path / "registrations.tsv").string());
    // Match the existing Unified flow fixture: never share or mutate the
    // operator/default plugin registry across separate executable tests.
    Environment registry("GST_REGISTRY_1_0", (temp.path / "registry.bin").string());
    Environment registryAlias("GST_REGISTRY", (temp.path / "registry.bin").string());
    Child child(exe, temp.path, true, true);
    const auto trace = temp.path / "trace.jsonl";
    unsigned short port{};
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        do {
            require(child.alive(), "mixed child must start real HID owner instead of rejecting --with-hid");
            std::istringstream lines(read(trace)); std::string line;
            while (std::getline(lines, line)) {
                if (field(line,"event") == "started") {
                    require(field(line,"hidEnabled") == "true" && field(line,"capacity") == "4" &&
                        field(line,"presentationCapacity") == "4" && field(line,"contentAdaptation") == "auto-fit" &&
                        field(line,"randomPasswordPerCastingSession") == "false", "actual mixed entry applies shared capacity four and no-password configuration");
                    require(field(line,"audioControlMode")=="manual"&&field(line,"audioMixMode")=="mix","actual mixed entry independently applies both audio policies");
                    port = static_cast<unsigned short>(std::stoul(field(line,"port")));
                }
            }
            if (port) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while (std::chrono::steady_clock::now() < deadline);
        require(port != 0,"mixed receiver must advertise after both owners start");
    } catch (...) {
        std::cerr << "mixed startup trace: " << read(trace) << "\nmixed startup stderr: " << read(temp.path / "stderr.txt") << '\n';
        throw;
    }
    waitFor([&]{return read(trace).find("\"axentRunning\":true") != std::string::npos &&
        read(trace).find("\"hidTransport\":\"none\"") != std::string::npos &&
        read(trace).find("\"parkedProjections\":[]") != std::string::npos;},
        "synthetic flow exposes separate parked lifecycle state without opening physical receivers");
    TimingPeer timing(24000); Client peer(port); peer.timingPort=timing.port;
    require(peer.setup("mixed-peer").status==470,"mixed no-password launch preserves verified-peer requirement");
    peer.verify(); peer.fairplay(); require(peer.setup("mixed-peer").status==200,"mixed entry accepts verified AirPlay without password");
    require(!std::filesystem::exists(temp.path / "passwords.txt"),"no-password mixed startup never creates a secret display");
    require(child.exitCode()==0,"mixed entry owns bounded teardown of both protocol providers");
    require(read(trace).find("\"reason\":\"time-limit\"") != std::string::npos,"mixed entry finishes at its declared boundary");
    const auto output=read(trace);
    const auto stopping=output.find("\"event\":\"presentation-stopping\"");
    const auto lastTransportClose=output.rfind("\"stage\":\"closed\"");
    require(stopping!=std::string::npos&&lastTransportClose!=std::string::npos&&stopping<lastTransportClose&&
        lastTransportClose<output.find("\"event\":\"finished\""),
        "actual entry marks presentation stopping before blocking protocol close and final completion");
    require(output.find("\"controlsSealed\":false",stopping)!=std::string::npos,
        "synthetic controls-none run must not falsely claim a WebView seal");
    for(const auto* bad:{L" --audio-control-mode invalid",L" --audio-mix-mode invalid",L" --audio-control-mode manual --audio-control-mode automatic",L" --controls invalid",L" --controls webview",
        L" --with-webcast",L" --webcast-code-file nowhere",L" --webcast-url wss://cast.nearhub.us/",
        L" --with-webcast --webcast-code-file nowhere --webcast-url ws://cast.nearhub.us/",L" --with-webcast --with-webcast",L" --seconds 601",L" --until-closed"}) {
        PrivateDirectory invalid;
        Child rejected(exe,invalid.path,true,true,bad);
        require(rejected.exitCode(4000)!=0&&!std::filesystem::exists(invalid.path/"receiver.pem"),"invalid/duplicate UI or audio settings fail before any key generation or discovery");
    }
    std::cout << "mixed actual executable startup/capacity/auth/lifecycle passed\n";
}
}
int wmain(int argc, wchar_t** argv) {
    WSADATA wsa{};
    if ((argc != 3 && argc != 4) || (argc == 4 && std::wstring(argv[3]) != L"--unified" && std::wstring(argv[3]) != L"--mixed" && std::wstring(argv[3]) != L"--until-closed") ||
        WSAStartup(MAKEWORD(2, 2), &wsa)) return 2;
    try { if(argc==4 && std::wstring(argv[3])==L"--until-closed")verifyUntilClosed(argv[1],argv[2]);else if(argc==4 && std::wstring(argv[3])==L"--mixed") verifyMixed(argv[1],argv[2]); else verify(argv[1], argv[2], argc == 4); WSACleanup(); return 0; }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; WSACleanup(); return 1; }
}
