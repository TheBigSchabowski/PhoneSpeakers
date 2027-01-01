// Makes paired Android phones and Macs a loudspeaker of this computer. They show up in PipeWire
// as an output called "WLAN-Lautsprecher" while at least one of them is connected.
//
//   phone-speakers run              the service itself
//   phone-speakers pair             shows a QR code and waits for the phone
//   phone-speakers pair --link      the same code as text, for a Mac
//   phone-speakers status           who is connected, and how well
//   phone-speakers watch            the same as JSON, a line for every change; for a status bar
//   phone-speakers forget NAME      a phone has to be paired again
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <pipewire/pipewire.h>
#include <signal.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/latency-utils.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>

#include "Speakers.h"

namespace {

namespace fs = std::filesystem;
constexpr int kRate = 48000;
constexpr double kPairSeconds = 300;
std::atomic<bool> gStop{false};

std::string environment(const char* name) {
    const char* value = getenv(name);
    return value ? value : "";
}

// ---- What stays on disk ---------------------------------------------------------------

class Store {
public:
    Store() {
        mFolder = environment("PHONE_SPEAKERS_DIR");
        if (mFolder.empty()) {
            const std::string config = environment("XDG_CONFIG_HOME");
            mFolder = (config.empty() ? fs::path(environment("HOME")) / ".config" : fs::path(config)) / "phone-speakers";
        }
        fs::create_directories(mFolder);
        chmod(mFolder.c_str(), 0700);
    }

    // This computer's identity. Losing it means pairing every phone again.
    bool identity(secure::KeyPair& me) {
        const fs::path file = mFolder / "key";
        std::string text;
        if (std::ifstream in(file); in >> text) {
            secure::Key secret;
            if (!secure::fromText(text, secret)) {
                fprintf(stderr, "%s is damaged. Delete it and pair the phones again.\n", file.c_str());
                return false;
            }
            me = secure::KeyPair::from(secret);
            return true;
        }
        me = secure::KeyPair::random();
        return replace(file, secure::toText(me.secret.data(), me.secret.size()) + "\n");
    }

    // One line each: public key, name.
    std::vector<Speakers::Paired> phones() {
        std::vector<Speakers::Paired> list;
        std::ifstream in(mFolder / "phones");
        for (std::string line; std::getline(in, line);) {
            Speakers::Paired phone;
            const size_t space = line.find(' ');
            if (space != std::string::npos && secure::fromText(line.substr(0, space), phone.key)) {
                phone.name = line.substr(space + 1);
                list.push_back(phone);
            }
        }
        return list;
    }

    bool save(const std::vector<Speakers::Paired>& phones) {
        std::string text;
        for (const auto& phone : phones) {
            text += secure::toText(phone.key.data(), phone.key.size()) + " " + phone.name + "\n";
        }
        return replace(mFolder / "phones", text);
    }

private:
    // Readable by this user only, and never half written.
    static bool replace(const fs::path& file, const std::string& text) {
        const std::string temporary = file.string() + ".new";
        const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        const bool good = fd >= 0 && ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && fsync(fd) == 0;
        if (fd >= 0) {
            close(fd);
        }
        if (!good || rename(temporary.c_str(), file.c_str()) != 0) {
            perror(file.c_str());
            return false;
        }
        return true;
    }

    fs::path mFolder;
};

// ---- The output programs see ------------------------------------------------------------

class Sink {
public:
    explicit Sink(Speakers& speakers) : mSpeakers(speakers) {
        pw_init(nullptr, nullptr);
        mLoop = pw_thread_loop_new("phone-speakers", nullptr);
        pw_thread_loop_start(mLoop);
    }
    ~Sink() {
        close();
        pw_thread_loop_stop(mLoop);
        pw_thread_loop_destroy(mLoop);
        pw_deinit();
    }

    bool open() {
        pw_thread_loop_lock(mLoop);
        pw_properties* props = pw_properties_new(
                PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CLASS, "Audio/Sink", PW_KEY_NODE_NAME, "phone-speakers",
                PW_KEY_NODE_DESCRIPTION, "WLAN-Lautsprecher", PW_KEY_NODE_VIRTUAL, "true", PW_KEY_NODE_LATENCY,
                "128/48000", PW_KEY_DEVICE_ICON_NAME, "phone",
                // Below real devices: becomes the default only when somebody chooses it.
                PW_KEY_PRIORITY_SESSION, "50", PW_KEY_PRIORITY_DRIVER, "1", nullptr);
        static const pw_stream_events events = [] {
            pw_stream_events e{};
            e.version = PW_VERSION_STREAM_EVENTS;
            e.state_changed = [](void* self, pw_stream_state, pw_stream_state state, const char* error) {
                static_cast<Sink*>(self)->onState(state, error);
            };
            e.io_changed = [](void* self, uint32_t id, void* area, uint32_t) {
                if (id == SPA_IO_Position) static_cast<Sink*>(self)->mPosition = static_cast<spa_io_position*>(area);
            };
            e.process = [](void* self) { static_cast<Sink*>(self)->onProcess(); };
            return e;
        }();
        mBroken.store(false);
        mReported = -1;
        mPosition = nullptr;
        mStream = pw_stream_new_simple(pw_thread_loop_get_loop(mLoop), "WLAN-Lautsprecher", props, &events, this);
        bool good = mStream != nullptr;
        if (good) {
            uint8_t buffer[1024];
            spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof buffer);
            spa_audio_info_raw info{};
            info.format = SPA_AUDIO_FORMAT_F32;
            info.rate = kRate;
            info.channels = 2;
            info.position[0] = SPA_AUDIO_CHANNEL_FL;
            info.position[1] = SPA_AUDIO_CHANNEL_FR;
            const spa_pod* params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
            good = pw_stream_connect(mStream, PW_DIRECTION_INPUT, PW_ID_ANY,
                                     static_cast<pw_stream_flags>(PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS),
                                     params, 1) == 0;
        }
        pw_thread_loop_unlock(mLoop);
        if (!good) {
            close();
        }
        return good;
    }

    void close() {
        pw_thread_loop_lock(mLoop);
        if (mStream) {
            pw_stream_destroy(mStream);
            mStream = nullptr;
        }
        pw_thread_loop_unlock(mLoop);
    }

    bool isOpen() const { return mStream != nullptr; }
    bool broken() const { return mBroken.load(); }
    bool streaming() const { return mStreaming.load(); }

    // Lets video players hold the picture back by what the phones need.
    void reportDelay(double ms) {
        if (!mStream || std::fabs(ms - mReported) < 3) {
            return;
        }
        mReported = ms;
        pw_thread_loop_lock(mLoop);
        uint8_t buffer[512];
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof buffer);
        spa_process_latency_info own{};
        own.ns = static_cast<decltype(own.ns)>(ms * 1e6);
        // The node's own delay is for display, programs look at the one of its inputs.
        spa_latency_info input{};
        input.direction = SPA_DIRECTION_INPUT;
        input.min_ns = input.max_ns = own.ns;
        const spa_pod* params[] = {spa_latency_build(&builder, SPA_PARAM_Latency, &input),
                                   spa_process_latency_build(&builder, SPA_PARAM_ProcessLatency, &own)};
        pw_stream_update_params(mStream, params, 2);
        pw_thread_loop_unlock(mLoop);
    }

private:
    void onState(pw_stream_state state, const char* error) {
        mStreaming.store(state == PW_STREAM_STATE_STREAMING);
        if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED) {
            if (error) {
                fprintf(stderr, "PipeWire: %s\n", error);
            }
            mBroken.store(true);
        }
    }

    void onProcess() {
        pw_buffer* buffer = pw_stream_dequeue_buffer(mStream);
        if (!buffer) {
            return;
        }
        const spa_data& data = buffer->buffer->datas[0];
        if (data.data && data.chunk) {
            const uint32_t offset = std::min(data.chunk->offset, data.maxsize);
            const uint32_t size = std::min(data.chunk->size, data.maxsize - offset);
            const auto frames = static_cast<int>(size / (2 * sizeof(float)));
            const auto now = static_cast<int64_t>(pw_stream_get_nsec(mStream));
            // The start of this cycle is steadier than the moment this thread got its turn.
            const int64_t cycle = mPosition ? static_cast<int64_t>(mPosition->clock.nsec) : now;
            if (frames > 0) {
                mSpeakers.write(reinterpret_cast<const float*>(static_cast<const uint8_t*>(data.data) + offset), frames,
                                std::llabs(now - cycle) < 200000000 ? cycle : now);
            }
        }
        pw_stream_queue_buffer(mStream, buffer);
    }

    Speakers& mSpeakers;
    pw_thread_loop* mLoop = nullptr;
    pw_stream* mStream = nullptr;
    spa_io_position* mPosition = nullptr;
    std::atomic<bool> mBroken{false}, mStreaming{false};
    double mReported = -1;
};

// ---- "pair", "status" and "forget" talk to the service through this socket ----------------

std::string socketPath() {
    std::string folder = environment("PHONE_SPEAKERS_DIR");
    if (folder.empty()) {
        folder = environment("XDG_RUNTIME_DIR");
    }
    return folder.empty() ? "" : folder + "/phone-speakers.sock";
}

bool socketAddress(sockaddr_un& address) {
    const std::string path = socketPath();
    address = {};
    address.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof address.sun_path) {
        return false;
    }
    std::strcpy(address.sun_path, path.c_str());
    return true;
}

std::string escaped(const std::string& text) {
    std::string out;
    for (const unsigned char c : text) {
        if (isalnum(c) || c == '-' || c == '.' || c == '_') {
            out += static_cast<char>(c);
        } else {
            char two[4];
            snprintf(two, sizeof two, "%%%02X", c);
            out += two;
        }
    }
    return out;
}

std::string hostName() {
    char name[256] = "";
    gethostname(name, sizeof name - 1);
    return name[0] ? name : "Linux-PC";
}

// Private addresses of real network cards; containers and tunnels are of no use to a phone.
std::string localAddresses() {
    std::string list;
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) {
        return list;
    }
    for (const ifaddrs* i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP) ||
            !fs::exists(std::string("/sys/class/net/") + i->ifa_name + "/device")) {
            continue;
        }
        char text[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr, text, sizeof text);
        list += (list.empty() ? "" : ",") + std::string(text);
    }
    freeifaddrs(all);
    return list;
}

class Control {
public:
    bool listen() {
        sockaddr_un address;
        if (!socketAddress(address)) {
            fprintf(stderr, "XDG_RUNTIME_DIR is missing\n");
            return false;
        }
        unlink(address.sun_path);
        mSocket = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        const mode_t before = umask(0077);
        const bool good = bind(mSocket, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0 && ::listen(mSocket, 4) == 0;
        umask(before);
        if (!good) {
            perror(address.sun_path);
        }
        return good;
    }
    ~Control() {
        if (mSocket >= 0) {
            close(mSocket);
            unlink(socketPath().c_str());
        }
        if (mWaiting >= 0) {
            close(mWaiting);
        }
        for (const Watcher& watcher : mWatchers) {
            close(watcher.client);
        }
    }

    void serve(int milliseconds, Speakers& speakers, Store& store, const Sink& sink, const secure::KeyPair& me, uint16_t port) {
        pollfd waiting{mSocket, POLLIN, 0};
        poll(&waiting, 1, milliseconds);
        const int client = accept4(mSocket, nullptr, nullptr, SOCK_CLOEXEC);
        if (client >= 0) {
            const timeval patience{1, 0};
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
            char text[256];
            const ssize_t got = read(client, text, sizeof text);
            std::string command(text, got > 0 ? static_cast<size_t>(got) : 0);
            while (!command.empty() && command.back() == '\n') command.pop_back();
            if (command == "pair") {
                if (mWaiting >= 0) {
                    say(mWaiting, "replaced\n");
                    close(mWaiting);
                }
                const auto token = speakers.openPairing(kPairSeconds);
                say(client, "phonespeakers://pair?v=2&k=" + secure::toText(me.open.data(), me.open.size()) +
                                    "&t=" + secure::toText(token.data(), token.size()) + "&p=" + std::to_string(port) +
                                    "&h=" + localAddresses() + "&n=" + escaped(hostName()) + "\n");
                fcntl(client, F_SETFL, O_NONBLOCK);
                mWaiting = client;  // hears about the result
                return;
            }
            if (command == "watch" && mWatchers.size() < 16) {
                mWatchers.push_back({client, ""});
                mTold = 0;
                return;
            }
            if (command == "status") {
                say(client, status(speakers, sink));
            } else if (command.starts_with("forget ")) {
                const std::string name = command.substr(7);
                size_t count = 0;
                for (const auto& phone : speakers.paired()) {
                    if (phone.name == name) {
                        speakers.forget(phone.key);
                        ++count;
                    }
                }
                store.save(speakers.paired());
                say(client, count ? name + " ist vergessen.\n" : "Kein gekoppeltes Handy heißt " + name + ".\n");
            }
            close(client);
        }
        if (mWaiting >= 0) {
            char byte;
            const ssize_t got = recv(mWaiting, &byte, 1, MSG_DONTWAIT);
            const bool gone = got == 0 || (got < 0 && errno != EAGAIN);
            const auto state = speakers.pairingState();
            // Used, but the name is still on its way here: next time.
            if (gone || state == Speakers::Pairing::kClosed || !mPairedName.empty()) {
                // Closed by the user: the code on the screen dies with the window.
                if (gone) {
                    speakers.closePairing();
                }
                say(mWaiting, mPairedName.empty() ? "expired\n" : "paired " + mPairedName + "\n");
                close(mWaiting);
                mWaiting = -1;
            }
        }
        mPairedName.clear();
        tellWatchers(speakers, sink);
    }

    void paired(const std::string& name) { mPairedName = name; }

private:
    static void say(int client, const std::string& text) { send(client, text.data(), text.size(), MSG_NOSIGNAL); }

    struct Watcher {
        int client;
        std::string last;
    };

    // At most once a second, and only what is new.
    void tellWatchers(Speakers& speakers, const Sink& sink) {
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (mWatchers.empty() || now.tv_sec == mTold) {
            return;
        }
        mTold = now.tv_sec;
        const std::string text = json(speakers, sink);
        std::erase_if(mWatchers, [&](Watcher& watcher) {
            char byte;
            bool gone = recv(watcher.client, &byte, 1, MSG_DONTWAIT) == 0;
            if (!gone && watcher.last != text) {
                watcher.last = text;
                // One that does not read any more is dropped rather than waited for.
                gone = send(watcher.client, text.data(), text.size(), MSG_NOSIGNAL | MSG_DONTWAIT) != static_cast<ssize_t>(text.size());
            }
            if (gone) {
                close(watcher.client);
            }
            return gone;
        });
    }

    static std::string json(Speakers& speakers, const Sink& sink) {
        const auto quoted = [](const std::string& text) {
            std::string out = "\"";
            for (const char c : text) {
                if (c == '"' || c == '\\') out += '\\';
                out += static_cast<unsigned char>(c) < 32 ? ' ' : c;
            }
            return out + "\"";
        };
        const auto phones = speakers.phones();
        std::ostringstream out;
        out << "{\"running\":true,\"playing\":" << (sink.streaming() ? "true" : "false")
            << ",\"delay\":" << std::lround(speakers.delaySeconds() * 1000) << ",\"phones\":[";
        bool first = true;
        for (const auto& phone : speakers.paired()) {
            const auto on = std::find_if(phones.begin(), phones.end(), [&](const auto& p) { return p.key == phone.key; });
            const bool connected = on != phones.end();
            out << (first ? "" : ",") << "{\"name\":" << quoted(phone.name) << ",\"connected\":" << (connected ? "true" : "false")
                << ",\"gaps\":" << (connected ? on->gaps : 0) << "}";
            first = false;
        }
        out << "]}\n";
        return out.str();
    }

    static std::string status(Speakers& speakers, const Sink& sink) {
        std::ostringstream out;
        const auto phones = speakers.phones();
        const auto paired = speakers.paired();
        if (paired.empty()) {
            out << "Noch kein Handy gekoppelt: phone-speakers pair\n";
        }
        for (const auto& phone : paired) {
            const auto on = std::find_if(phones.begin(), phones.end(), [&](const auto& p) { return p.key == phone.key; });
            out << phone.name << ": ";
            if (on == phones.end()) {
                out << "nicht verbunden\n";
                continue;
            }
            static constexpr const char* sides[] = {"links", "stereo", "rechts"};
            char numbers[128];
            snprintf(numbers, sizeof numbers, "braucht %.0f ms, %u Pakete verloren, %u Lücken", on->needMs, on->lost, on->gaps);
            out << "verbunden (" << on->address << ", " << sides[on->side] << "), " << numbers << "\n";
        }
        if (!phones.empty()) {
            char text[96];
            snprintf(text, sizeof text, "Verzögerung %.0f ms, %s\n", speakers.delaySeconds() * 1000,
                     sink.streaming() ? "es spielt etwas" : "gerade still");
            out << text;
        }
        return out.str();
    }

    int mSocket = -1, mWaiting = -1;
    std::vector<Watcher> mWatchers;
    time_t mTold = 0;
    std::string mPairedName;
};

int run(uint16_t port) {
    Store store;
    secure::KeyPair me;
    if (!store.identity(me)) {
        return 1;
    }
    Speakers speakers;
    std::mutex mutex;
    std::string fresh;  // handed from the network thread to this one
    speakers.onPaired = [&](const Speakers::Paired& phone) {
        const std::lock_guard<std::mutex> lock(mutex);
        fresh = phone.name;
    };
    if (!speakers.start(kRate, me, hostName(), store.phones(), port)) {
        fprintf(stderr, "UDP port %d is busy. Is phone-speakers running already?\n", port);
        return 1;
    }
    Control control;
    if (!control.listen()) {
        return 1;
    }
    signal(SIGINT, [](int) { gStop.store(true); });
    signal(SIGTERM, [](int) { gStop.store(true); });
    Sink sink(speakers);
    printf("phone-speakers wartet auf UDP-Port %d, %zu Handy(s) gekoppelt\n", port, speakers.paired().size());
    fflush(stdout);
    size_t connected = 0;
    timespec lastTry{};
    while (!gStop.load()) {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (!fresh.empty()) {
                store.save(speakers.paired());
                control.paired(fresh);
                fresh.clear();
            }
        }
        control.serve(200, speakers, store, sink, me, port);
        const size_t count = speakers.phones().size();
        if (count != connected) {
            printf("%zu Handy(s) verbunden\n", count);
            fflush(stdout);
            connected = count;
        }
        // Like headphones: the output exists while somebody can hear it.
        if (sink.isOpen() && (count == 0 || sink.broken())) {
            sink.close();
        }
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (!sink.isOpen() && count > 0 && now.tv_sec != lastTry.tv_sec) {
            lastTry = now;
            sink.open();
        }
        sink.reportDelay(speakers.delaySeconds() * 1000);
    }
    sink.close();
    return 0;
}

// ---- Commands ---------------------------------------------------------------------------

int ask(const std::string& command, bool quiet = false) {
    sockaddr_un address;
    const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (!socketAddress(address) || connect(s, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) {
        if (!quiet) {
            fprintf(stderr, "Der Dienst läuft nicht: systemctl --user start phone-speakers\n");
        }
        close(s);
        return -1;
    }
    (void)!::write(s, command.data(), command.size());
    return s;
}

std::string line(int s) {
    std::string text;
    for (char c; read(s, &c, 1) == 1 && c != '\n';) text += c;
    return text;
}

// Never ends by itself: waits for the service when it is off.
int watch() {
    bool told = false;
    for (;;) {
        const int s = ask("watch\n", true);
        if (s >= 0) {
            for (std::string text; !(text = line(s)).empty();) {
                if (printf("%s\n", text.c_str()) < 0 || fflush(stdout) != 0) return 1;
            }
            close(s);
            told = false;
        }
        if (!told) {
            if (puts("{\"running\":false,\"playing\":false,\"delay\":0,\"phones\":[]}") < 0 || fflush(stdout) != 0) return 1;
            told = true;
        }
        sleep(2);
    }
}

int pair(const std::string& image) {
    // Interrupted, it still takes the code off the disk.
    struct sigaction stop{};
    stop.sa_handler = [](int) {};
    sigaction(SIGTERM, &stop, nullptr);
    sigaction(SIGINT, &stop, nullptr);
    const int s = ask("pair\n");
    if (s < 0) {
        return 1;
    }
    const std::string link = line(s);
    // By a pipe, so the code never shows up in the list of processes.
    const auto draw = [&](std::vector<const char*> arguments) {
        int ends[2];
        if (pipe(ends) != 0) return false;
        const pid_t child = fork();
        if (child == 0) {
            dup2(ends[0], 0);
            close(ends[1]);
            arguments.push_back(nullptr);
            execvp(arguments[0], const_cast<char**>(arguments.data()));
            _exit(127);
        }
        close(ends[0]);
        (void)!::write(ends[1], link.data(), link.size());
        close(ends[1]);
        int result = 1;
        waitpid(child, &result, 0);
        return result == 0;
    };
    if (image == "--link") {
        // Closed right away: "phone-speakers pair --link | ssh mac pbcopy" waits for the end.
        printf("%s\n", link.c_str());
        fflush(stdout);
        dup2(STDERR_FILENO, STDOUT_FILENO);
        printf("Diesen Code am Mac in „Mac-Lautsprecher“ einfügen. Er gilt 5 Minuten.\n");
    } else {
        const mode_t before = umask(0077);
        const bool drawn = image.empty() ? draw({"qrencode", "-t", "ansiutf8", "-m", "2"})
                                         : draw({"qrencode", "-t", "PNG", "-s", "10", "-m", "4", "-o", image.c_str()});
        umask(before);
        if (!drawn) {
            printf("%s\n\n(Mit installiertem qrencode erscheint hier ein QR-Code.)\n", link.c_str());
        }
        printf("In der App „Handy-Lautsprecher“ auf „Mit PC koppeln“ tippen und den Code scannen. Er gilt 5 Minuten.\n");
    }
    fflush(stdout);
    const std::string result = line(s);
    if (!image.empty() && image != "--link") {
        unlink(image.c_str());
    }
    if (result.starts_with("paired ")) {
        printf("%s ist gekoppelt.\n", result.substr(7).c_str());
        return 0;
    }
    puts(result == "expired" ? "Der Code ist abgelaufen." : "Die Kopplung wurde abgebrochen.");
    return 1;
}

int simple(const std::string& command) {
    const int s = ask(command);
    if (s < 0) {
        return 1;
    }
    char text[1024];
    for (ssize_t got; (got = read(s, text, sizeof text)) > 0;) fwrite(text, 1, static_cast<size_t>(got), stdout);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string command = argc > 1 ? argv[1] : "", value = argc > 2 ? argv[2] : "";
    if (command == "run") {
        const int port = environment("PHONE_SPEAKERS_PORT").empty() ? net::kPort : atoi(environment("PHONE_SPEAKERS_PORT").c_str());
        return run(static_cast<uint16_t>(port));
    }
    if (command == "pair") return pair(value);
    if (command == "status") return simple("status\n");
    if (command == "watch") return watch();
    if (command == "forget" && !value.empty()) return simple("forget " + value + "\n");
    fprintf(stderr, "phone-speakers run | pair [bild.png | --link] | status | watch | forget NAME\n");
    return 2;
}
