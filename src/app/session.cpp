#include "app/session.hpp"

#include <algorithm>
#include <array>
#include <boost/asio/post.hpp>
#include <cstring>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>
#include <stdexcept>

namespace craftcan {
namespace {

using nlohmann::json;
namespace asio = boost::asio;
namespace fs = std::filesystem;

constexpr std::uint64_t max_trace_size = 8ULL << 30;
constexpr std::uint64_t max_dbc_size = 32ULL << 20;

double seconds(std::int64_t t_ns) { return static_cast<double>(t_ns) / 1e9; }

MessageKey key_from(const json& j) {
    return {j.at("channel").get<std::uint8_t>(), j.at("extended").get<bool>(),
            j.at("id").get<std::uint32_t>()};
}

json to_json(const MessageKey& key) {
    return {{"channel", key.channel}, {"id", key.id}, {"extended", key.extended}};
}

MessageRules rules_from(const json& j) {
    MessageRules rules;
    rules.key = key_from(j.at("key"));
    for (const auto& e : j.value("edits", json::array())) {
        Edit edit;
        if (e.contains("signal")) {
            edit.signal = e.at("signal").get<std::string>();
            if (edit.signal.empty()) throw std::invalid_argument("signal à modifier non précisé");
        } else {
            edit.byte = e.at("byte").get<unsigned>();
        }
        const auto operation = e.at("operation").get<std::string>();
        if (operation == "set") edit.operation = Operation::Set;
        else if (operation == "add") edit.operation = Operation::Add;
        else if (operation == "scale") edit.operation = Operation::Scale;
        else throw std::invalid_argument("opération inconnue : " + operation);
        edit.value = e.at("value").get<double>();
        rules.edits.push_back(edit);
    }
    if (const auto c = j.find("counter"); c != j.end() && !c->is_null())
        rules.counter = CounterRule{c->at("signal"), c->value("maximum", std::uint64_t{0})};
    if (const auto c = j.find("checksum"); c != j.end() && !c->is_null())
        rules.checksum = ChecksumRule{c->at("signal"), c->at("algorithm"),
                                      c->at("first_byte").get<unsigned>(),
                                      c->at("last_byte").get<unsigned>()};
    return rules;
}

std::vector<MessageRules> all_rules(const json& request) {
    std::vector<MessageRules> rules;
    for (const auto& r : request.at("rules")) rules.push_back(rules_from(r));
    return rules;
}

json trace_json(unsigned number, const Trace& trace) {
    const auto& frames = trace.content.frames;
    return {{"trace", number},
            {"name", trace.name},
            {"origin", trace.origin ? json(*trace.origin) : json()},
            {"frames", frames.size()},
            {"duration", frames.empty() ? 0 : seconds(frames.back().t_ns - frames.front().t_ns)},
            {"channels", trace.content.channels},
            {"rejected_lines", trace.content.rejected_lines},
            {"errors", trace.content.errors}};
}

json signal_json(const Signal& s) {
    json names = json::object();
    for (const auto& [value, text] : s.names) names[std::to_string(value)] = text;
    return {{"name", s.name},       {"unit", s.unit},       {"comment", s.comment},
            {"minimum", s.minimum}, {"maximum", s.maximum}, {"bits", s.bit_size},
            {"names", names}};
}

const char* name_of(ChannelState state) {
    switch (state) {
        case ChannelState::ListenOnly: return "listen";
        case ChannelState::Active: return "active";
        case ChannelState::Armed: return "armed";
    }
    return "";
}

ChannelState state_from(const std::string& name) {
    for (const auto s : {ChannelState::ListenOnly, ChannelState::Active, ChannelState::Armed})
        if (name == name_of(s)) return s;
    throw std::invalid_argument("état de canal inconnu : " + name);
}

const char* name_of(StopReason reason) {
    switch (reason) {
        case StopReason::None: return "none";
        case StopReason::EndOfTrace: return "end_of_trace";
        case StopReason::User: return "user";
        case StopReason::EmergencyStop: return "emergency_stop";
        case StopReason::LinkLost: return "link_lost";
        case StopReason::Conflict: return "conflict";
        case StopReason::TooLate: return "too_late";
        case StopReason::BusError: return "bus_error";
    }
    return "";
}

// Nom de fichier sans chemin ni caractère spécial, tel qu'il sera sur le disque.
std::string safe_name(const std::string& name) {
    std::string out;
    for (const char c : name.substr(0, 100)) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        out += plain ? c : '_';
    }
    while (!out.empty() && out.front() == '.') out.erase(0, 1);
    return out.empty() ? "trace" : out;
}

fs::path unused_path(const fs::path& directory, const std::string& name) {
    const fs::path file = safe_name(name);
    for (int i = 1;; ++i) {
        auto candidate = directory / file;
        if (i > 1)
            candidate = directory / (file.stem().string() + "-" + std::to_string(i) +
                                     file.extension().string());
        if (!fs::exists(candidate)) return candidate;
    }
}

// Réduit une courbe en gardant le minimum et le maximum de chaque intervalle, dans l'ordre.
void decimate(std::vector<double>& x, std::vector<double>& y, std::size_t points) {
    const auto buckets = std::max<std::size_t>(points / 2, 1);
    if (x.size() <= buckets * 2) return;
    std::size_t out = 0;
    const auto count = x.size();
    for (std::size_t b = 0; b < buckets; ++b) {
        const auto begin = count * b / buckets;
        const auto end = count * (b + 1) / buckets;
        auto low = begin;
        auto high = begin;
        for (auto i = begin; i < end; ++i) {
            if (y[i] < y[low]) low = i;
            if (y[i] > y[high]) high = i;
        }
        // out ne dépasse jamais begin : on n'écrase pas de valeur encore à lire.
        const auto first = std::min(low, high);
        const auto second = std::max(low, high);
        const double x1 = x[first], y1 = y[first], x2 = x[second], y2 = y[second];
        x[out] = x1;
        y[out++] = y1;
        if (second != first) {
            x[out] = x2;
            y[out++] = y2;
        }
    }
    x.resize(out);
    y.resize(out);
}

}  // namespace

struct Session::Upload {
    std::uint32_t id = 0;
    std::string name;
    bool is_dbc = false;
    std::uint64_t size = 0;
    std::uint64_t received = 0;
    bool writing = false;  // un bloc attend son écriture : le client doit patienter
    std::string text;    // DBC, gardé en mémoire
    fs::path path;       // trace
    std::ofstream file;  // utilisé seulement dans le fil d'analyse
};

struct Session::Analysis {
    fs::path directory;
    std::optional<Dbc> dbc;
    std::string dbc_name;
    std::map<unsigned, Trace> traces;
    unsigned last_trace = 0;

    const Trace& trace(const json& request) const {
        const auto it = traces.find(request.at("trace").get<unsigned>());
        if (it == traces.end()) throw std::invalid_argument("trace inconnue");
        return it->second;
    }
    const Dbc& need_dbc() const {
        if (!dbc) throw std::invalid_argument("chargez d'abord un DBC");
        return *dbc;
    }
    json add(Trace trace) {
        // La lecture, l'affichage et le rejeu supposent un ordre chronologique.
        std::ranges::stable_sort(trace.content.frames, {}, &Frame::t_ns);
        const auto number = ++last_trace;
        return trace_json(number, traces.emplace(number, std::move(trace)).first->second);
    }
    json dbc_json() const {
        if (!dbc) return nullptr;
        return {{"name", dbc_name},
                {"messages", dbc->messages().size()},
                {"warnings", dbc->warnings()}};
    }

    json state() const;
    json messages(const json& request) const;
    std::string series(std::uint32_t id, const json& request) const;
    json verify(const json& request) const;
    json prepare(const json& request);
};

json Session::Analysis::state() const {
    json list = json::array();
    for (const auto& [number, t] : traces) list.push_back(trace_json(number, t));
    return {{"dbc", dbc_json()}, {"traces", list}};
}

json Session::Analysis::messages(const json& request) const {
    struct Group {
        std::size_t count = 0;
        std::int64_t first = 0;
        std::int64_t last = 0;
        unsigned length = 0;
        bool fd = false;
    };
    std::map<MessageKey, Group> groups;
    for (const auto& f : trace(request).content.frames) {
        if (f.has(Frame::Error)) continue;
        auto& g = groups[key_of(f)];
        if (g.count++ == 0) g.first = f.t_ns;
        g.last = f.t_ns;
        g.length = std::max<unsigned>(g.length, f.len);
        g.fd = g.fd || f.has(Frame::Fd);
    }
    json list = json::array();
    for (const auto& [key, g] : groups) {
        const auto* m = dbc ? dbc->find(key.id, key.extended) : nullptr;
        json signals = json::array();
        if (m)
            for (const auto& s : m->signals) signals.push_back(signal_json(s));
        const auto period = g.count < 2 ? json()
                                        : json(static_cast<double>(g.last - g.first) / 1e6 /
                                               static_cast<double>(g.count - 1));
        list.push_back({{"key", to_json(key)},
                        {"count", g.count},
                        {"period_ms", period},
                        {"length", g.length},
                        {"fd", g.fd},
                        {"name", m ? json(m->name) : json()},
                        {"transmitter", m ? m->transmitter : ""},
                        {"comment", m ? m->comment : ""},
                        {"signals", signals}});
    }
    return list;
}

std::string Session::Analysis::series(std::uint32_t id, const json& request) const {
    const auto& frames = trace(request).content.frames;
    const auto key = key_from(request.at("key"));
    const auto* message = need_dbc().find(key.id, key.extended);
    const auto* signal = message ? message->find(request.at("signal")) : nullptr;
    if (!signal) throw std::invalid_argument("signal inconnu");
    const auto points = std::clamp<std::size_t>(request.at("points").get<std::size_t>(), 2, 100'000);
    const double from = request.value("from", -1e300);
    const double to = request.value("to", 1e300);

    std::vector<double> x;
    std::vector<double> y;
    const auto origin = frames.empty() ? 0 : frames.front().t_ns;
    for (const auto& f : frames) {
        if (key_of(f) != key || !message->contains(*signal, f)) continue;
        const auto t = seconds(f.t_ns - origin);
        if (t < from) continue;
        if (t > to) break;
        x.push_back(t);
        y.push_back(signal->physical(f));
    }
    decimate(x, y, points);

    // Petit-boutiste, comme toutes les cibles visées (x86-64 et ARM64).
    const auto count = static_cast<std::uint32_t>(x.size());
    std::string out(8 + 16 * x.size(), '\0');
    std::memcpy(out.data(), &id, 4);
    std::memcpy(out.data() + 4, &count, 4);
    if (count != 0) {
        std::memcpy(out.data() + 8, x.data(), 8 * x.size());
        std::memcpy(out.data() + 8 + 8 * x.size(), y.data(), 8 * y.size());
    }
    return out;
}

json Session::Analysis::verify(const json& request) const {
    const auto& frames = trace(request).content.frames;
    const auto describe = [&](const RuleCheck& c) -> json {
        return {{"checked", c.checked},
                {"mismatches", c.mismatches},
                {"first_mismatch",
                 c.first_mismatch
                     ? json(seconds(frames[*c.first_mismatch].t_ns - frames.front().t_ns))
                     : json()}};
    };
    json list = json::array();
    for (const auto& r : all_rules(request)) {
        json entry{{"key", to_json(r.key)}, {"counter", nullptr}, {"checksum", nullptr}};
        if (r.counter) entry["counter"] = describe(verify_counter(frames, need_dbc(), r.key, *r.counter));
        if (r.checksum)
            entry["checksum"] = describe(verify_checksum(frames, need_dbc(), r.key, *r.checksum));
        list.push_back(entry);
    }
    return list;
}

json Session::Analysis::prepare(const json& request) {
    const auto& origin = trace(request);
    const auto checks = verify(request);
    const bool doubtful = std::ranges::any_of(checks, [](const json& entry) {
        return std::ranges::any_of(std::array{"counter", "checksum"}, [&](const char* field) {
            const auto& c = entry.at(field);
            return !c.is_null() && (c.at("checked") == 0 || c.at("mismatches") != 0);
        });
    });
    if (doubtful && !request.value("force", false)) return {{"trace", nullptr}, {"checks", checks}};

    Trace variant;
    variant.name = request.at("name").get<std::string>();
    variant.origin = request.at("trace").get<unsigned>();
    variant.content.channels = origin.content.channels;
    static const Dbc no_dbc;  // suffit aux modifications par octet
    variant.content.frames =
        apply_rules(origin.content.frames, dbc ? *dbc : no_dbc, all_rules(request));
    return {{"trace", add(std::move(variant))}, {"checks", checks}};
}

Session::Session(asio::io_context& io, fs::path data_directory, ChannelOptions channel_options,
                 Send send)
    : io_(io),
      send_(std::move(send)),
      channel_options_(channel_options),
      analysis_(std::make_shared<Analysis>()) {
    analysis_->directory = std::move(data_directory) / "traces";
}

Session::~Session() {
    if (channel_) channel_->link_lost();  // avant toute attente
    cancel_upload();
    worker_.join();
}

void Session::connected() { ++client_; }

void Session::disconnected() {
    if (channel_) channel_->link_lost();
    ++load_epoch_;
    ++client_;
    cancel_upload();
}

void Session::cancel_upload() {
    if (upload_) asio::post(worker_, [u = upload_] {
        if (u->path.empty()) return;
        u->file.close();
        std::error_code ignored;
        fs::remove(u->path, ignored);  // import interrompu : le fichier est incomplet
    });
    upload_ = nullptr;
}

void Session::reply(std::uint32_t id, const json& result) {
    send_(json{{"id", id}, {"ok", true}, {"result", result}}.dump(-1, ' ', false,
                                                                 json::error_handler_t::replace),
          false);
}

void Session::fail(std::uint32_t id, const std::string& error) {
    send_(json{{"id", id}, {"ok", false}, {"error", error}}.dump(-1, ' ', false,
                                                                json::error_handler_t::replace),
          false);
}

void Session::run(std::uint32_t id, std::function<json(Analysis&)> work) {
    asio::post(worker_, [this, id, client = client_, work = std::move(work), a = analysis_] {
        json result;
        std::string error;
        try {
            result = work(*a);
        } catch (const json::exception&) {
            error = "commande mal formée";
        } catch (const std::bad_alloc&) {
            error = "mémoire insuffisante";
        } catch (const std::exception& e) {
            error = e.what();
        }
        asio::post(io_, [this, id, client, result = std::move(result), error = std::move(error)] {
            if (client != client_) return;
            if (!error.empty()) fail(id, error);
            else if (result.is_binary())
                send_({result.get_binary().begin(), result.get_binary().end()}, true);
            else reply(id, result);
        });
    });
}

Channel& Session::need_channel() const {
    if (!channel_) throw std::logic_error("ouvrez d'abord un canal");
    return *channel_;
}

void Session::send_status() {
    json channel;
    if (channel_) {
        // La capture n'est pas encore conservée : on vide la file pour borner la mémoire.
        (void)channel_->take_captured();
        const auto s = channel_->status();
        channel = {{"interface", s.interface},
                   {"virtual", s.is_virtual},
                   {"state", name_of(s.state)},
                   {"replaying", s.replaying},
                   {"stop_reason", name_of(s.stop_reason)},
                   {"error", s.error},
                   {"replay", s.loaded_trace},
                   {"sent", s.sent},
                   {"total", s.total},
                   {"max_late_ms", static_cast<double>(s.max_late_ns) / 1e6},
                   {"received", s.received},
                   {"lost", s.lost}};
    }
    send_(json{{"event", "status"}, {"channel", channel}}.dump(-1, ' ', false,
                                                              json::error_handler_t::replace),
          false);
}

bool Session::on_channel_command(std::uint32_t id, const std::string& cmd, const json& request) {
    if (cmd == "emergency_stop") {
        if (channel_) channel_->emergency_stop();
        ++load_epoch_;
        reply(id, nullptr);
    } else if (cmd == "stop") {
        need_channel().stop();
        reply(id, nullptr);
    } else if (cmd == "interfaces") {
        json list = json::array();
        for (const auto& i : list_interfaces())
            list.push_back({{"name", i.name}, {"virtual", i.is_virtual}, {"up", i.is_up}});
        reply(id, list);
    } else if (cmd == "open") {
        if (channel_ && channel_->status().state == ChannelState::Armed)
            throw std::logic_error("désarmez le canal avant d'en changer");
        ++load_epoch_;
        channel_ = nullptr;
        channel_ = std::make_shared<Channel>(request.at("interface").get<std::string>(),
                                             std::uint8_t{0}, channel_options_);
        reply(id, nullptr);
    } else if (cmd == "set_state") {
        need_channel().set_state(state_from(request.at("state").get<std::string>()));
        reply(id, nullptr);
    } else if (cmd == "load") {
        need_channel();
        run(id, [this, request, channel = channel_, epoch = load_epoch_.load()](Analysis& a) -> json {
            const auto& origin = a.trace(request).content.frames;
            std::set<MessageKey> keys;
            for (const auto& k : request.at("keys")) keys.insert(key_from(k));
            std::vector<Frame> frames;
            std::ranges::copy_if(origin, std::back_inserter(frames), [&](const Frame& f) {
                return !f.has(Frame::Error) && keys.contains(key_of(f));
            });
            const auto count = frames.size();
            if (epoch != load_epoch_) throw std::runtime_error("chargement du rejeu annulé");
            return {{"replay", channel->load(std::move(frames))}, {"frames", count}};
        });
    } else if (cmd == "start") {
        std::set<MessageKey> confirmed;
        for (const auto& k : request.at("confirmed")) confirmed.insert(key_from(k));
        json conflicts = json::array();
        for (const auto& k : need_channel().start(request.at("replay").get<std::uint32_t>(), confirmed))
            conflicts.push_back(to_json(k));
        reply(id, {{"started", conflicts.empty()}, {"conflicts", conflicts}});
    } else {
        return false;
    }
    return true;
}

void Session::on_text(std::string_view message) {
    if (channel_) channel_->link_alive();
    const auto request = json::parse(message, nullptr, false);
    if (!request.is_object() || !request.contains("cmd") || !request["cmd"].is_string()) return;
    const auto& cmd = request["cmd"].get_ref<const std::string&>();
    if (cmd == "heartbeat") return;
    if (!request.contains("id") || !request["id"].is_number_unsigned()) return;
    const auto id = request["id"].get<std::uint32_t>();

    try {
        if (on_channel_command(id, cmd, request)) return;
        if (cmd == "upload") return begin_upload(id, request);
    } catch (const json::exception&) {
        return fail(id, "commande mal formée");
    } catch (const std::exception& e) {
        return fail(id, e.what());
    }
    if (cmd == "state") {
        run(id, [](Analysis& a) { return a.state(); });
    } else if (cmd == "messages") {
        run(id, [request](Analysis& a) { return a.messages(request); });
    } else if (cmd == "series") {
        run(id, [id, request](Analysis& a) {
            const auto bytes = a.series(id, request);
            return json::binary({bytes.begin(), bytes.end()});
        });
    } else if (cmd == "algorithms") {
        json list = json::array();
        for (const auto& a : checksum_algorithms())
            list.push_back({{"name", a.name}, {"label", a.label}, {"bits", a.bits}});
        reply(id, list);
    } else if (cmd == "verify") {
        run(id, [request](Analysis& a) { return a.verify(request); });
    } else if (cmd == "prepare") {
        run(id, [request](Analysis& a) { return a.prepare(request); });
    } else {
        fail(id, "commande inconnue : " + cmd);
    }
}

void Session::begin_upload(std::uint32_t id, const json& request) {
    if (upload_) throw std::logic_error("un import est déjà en cours");
    auto upload = std::make_shared<Upload>();
    upload->id = id;
    upload->name = request.at("name").get<std::string>();
    upload->size = request.at("size").get<std::uint64_t>();
    const auto kind = request.at("kind").get<std::string>();
    upload->is_dbc = kind == "dbc";
    if (!upload->is_dbc && kind != "trace") throw std::invalid_argument("type de fichier inconnu");
    if (upload->size == 0) throw std::invalid_argument("le fichier est vide");
    if (upload->size > (upload->is_dbc ? max_dbc_size : max_trace_size))
        throw std::invalid_argument("le fichier est trop gros");
    if (!upload->is_dbc) {
        fs::create_directories(analysis_->directory);
        upload->path = unused_path(analysis_->directory, upload->name);
        upload->file.open(upload->path, std::ios::binary);
        if (!upload->file) throw std::runtime_error("écriture impossible dans " + upload->path.string());
    }
    upload_ = upload;
    send_(json{{"event", "upload"}, {"received", 0}}.dump(), false);
}

void Session::on_binary(std::string_view chunk) {
    if (channel_) channel_->link_alive();
    const auto upload = upload_;
    if (!upload) return;
    if (upload->writing || chunk.empty() || chunk.size() > upload->size - upload->received) {
        fail(upload->id, "import interrompu : bloc inattendu");
        return cancel_upload();
    }
    upload->received += chunk.size();
    upload->writing = true;
    const bool last = upload->received == upload->size;
    if (last) upload_ = nullptr;
    // Le bloc suivant n'est demandé qu'une fois celui-ci écrit : la mémoire reste bornée.
    asio::post(worker_, [this, upload, last, data = std::string(chunk)] {
        bool written = false;
        try {
            if (upload->is_dbc) upload->text += data;
            else upload->file.write(data.data(), static_cast<std::streamsize>(data.size()));
            written = upload->is_dbc || upload->file.good();
        } catch (const std::exception&) {
        }
        if (last) return;  // un échec se voit à la fermeture du fichier
        asio::post(io_, [this, upload, written] {
            if (upload != upload_) return;  // import annulé entre-temps
            upload->writing = false;
            if (written)
                return send_(json{{"event", "upload"}, {"received", upload->received}}.dump(), false);
            fail(upload->id, "écriture impossible : le disque est peut-être plein");
            cancel_upload();
        });
    });
    if (!last) return;
    run(upload->id, [upload](Analysis& a) -> json {
        if (upload->is_dbc) {
            if (upload->text.size() != upload->size) throw std::bad_alloc();
            a.dbc = Dbc::parse(std::move(upload->text));
            a.dbc_name = upload->name;
            return a.dbc_json();
        }
        try {
            upload->file.close();
            if (!upload->file)
                throw std::runtime_error("écriture impossible : le disque est peut-être plein");
            std::ifstream in(upload->path, std::ios::binary);
            Trace trace;
            trace.name = upload->name;
            trace.content = read_trace(in);
            if (trace.content.frames.empty()) throw std::runtime_error("aucune trame lisible dans ce fichier");
            return a.add(std::move(trace));
        } catch (...) {
            std::error_code ignored;
            fs::remove(upload->path, ignored);
            throw;
        }
    });
}

}  // namespace craftcan
