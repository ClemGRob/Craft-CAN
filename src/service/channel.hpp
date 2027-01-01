#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "service/bus.hpp"
#include "service/frame.hpp"

namespace craftcan {

enum class ChannelState { ListenOnly, Active, Armed };

enum class StopReason {
    None,
    EndOfTrace,
    User,
    EmergencyStop,
    LinkLost,
    Conflict,  // un ID rejoué a été émis par quelqu'un d'autre pendant le rejeu
    TooLate,   // le bus n'accepte plus les trames, ou la machine ne suit pas
    BusError,  // interface coupée, erreur d'émission, ou trames reçues perdues
};

struct ChannelOptions {
    // Liaison considérée comme perdue après ce délai sans signe de vie du client.
    std::chrono::milliseconds link_timeout{1000};
    // Un ID vu depuis moins longtemps que cela est en conflit. C'est aussi la durée d'écoute
    // exigée avant un rejeu. Un message plus lent échappe à ce contrôle, mais il arrête
    // le rejeu dès qu'il apparaît.
    std::chrono::milliseconds conflict_window{5000};
    // Au-delà de ce retard, on s'arrête au lieu d'émettre une rafale de trames périmées.
    std::chrono::milliseconds max_late{100};
};

struct ChannelStatus {
    std::string interface;
    bool is_virtual = false;
    ChannelState state = ChannelState::ListenOnly;
    bool replaying = false;
    StopReason stop_reason = StopReason::None;  // du dernier rejeu, ou du dernier désarmement
    std::string error;                          // dernière erreur du bus
    std::uint32_t loaded_trace = 0;             // 0 : aucune
    std::size_t sent = 0;
    std::size_t total = 0;
    std::int64_t replay_start_ns = 0;  // 0 tant que la première trame n'est pas due
    std::int64_t max_late_ns = 0;
    std::uint64_t received = 0;
    std::uint64_t lost = 0;
};

// Un canal : capture, état d'émission et rejeu d'une trace finale.
//
// Invariant de sûreté : toute émission se fait dans replay_loop, sous mutex_, après avoir vérifié
// l'état et la liaison. Quand emergency_stop() rend la main, plus aucune trame ne part.
class Channel {
public:
    Channel(const std::string& interface, std::uint8_t index, ChannelOptions options = {});
    ~Channel();
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    ChannelStatus status() const;
    // Trames capturées depuis le dernier appel, y compris les nôtres (Frame::Tx).
    std::vector<Frame> take_captured();
    // ID vus récemment, sans compter nos propres trames.
    std::set<MessageKey> active_ids() const;

    // ListenOnly -> Active -> Armed, sans saut. Redescendre arrête un rejeu en cours.
    // Lève std::logic_error si la transition est interdite.
    void set_state(ChannelState state);

    // Reçoit la trace finale, triée par horodatage, et renvoie son numéro, unique
    // dans tout le programme : un ancien numéro ne désigne jamais la trace d'un autre canal.
    // Lève std::invalid_argument si elle ne peut pas être émise telle quelle.
    std::uint32_t load(std::vector<Frame> trace);

    // Démarre le rejeu, ou renvoie les ID en conflit qui ne figurent pas dans `confirmed`.
    // Une liste vide veut dire que le rejeu a démarré. La première trame part une fois traité
    // tout ce qui était déjà reçu, au plus 100 ms plus tard. Lève std::logic_error si le canal
    // n'est pas armé, si le numéro n'est pas celui de la trace chargée, ou s'il faut encore écouter.
    std::vector<MessageKey> start(std::uint32_t trace, const std::set<MessageKey>& confirmed);

    void stop();            // arrêt demandé, le canal reste armé
    void emergency_stop();  // arrêt et désarmement
    void link_alive();      // signe de vie du client
    void link_lost();       // liaison fermée : n'attend pas le délai

private:
    class Guard;  // seule façon de prendre mutex_ hors de replay_loop

    void receive_loop();
    void replay_loop();
    void send_next(std::unique_lock<std::mutex>& lock, std::int64_t now);
    void observation_broken(const std::string& why);  // mutex_ tenu
    void halt(StopReason reason, bool disarm);  // mutex_ tenu
    std::set<MessageKey> active_ids_locked() const;

    const std::string interface_;
    const std::uint8_t index_;
    const ChannelOptions options_;
    Bus bus_;

    mutable std::mutex mutex_;
    mutable std::atomic<int> waiting_{0};
    std::condition_variable wake_;
    bool quit_ = false;
    ChannelState state_ = ChannelState::ListenOnly;
    std::int64_t link_seen_ns_ = 0;
    std::int64_t listening_since_ns_ = 0;  // 0 : pas de lecture valide depuis un incident
    std::uint64_t complete_reads_ = 0;  // lectures qui ont vidé la socket
    std::uint64_t first_send_read_ = 0;  // aucune émission avant cette lecture
    std::uint64_t lost_ = 0;
    std::map<MessageKey, std::int64_t> last_seen_;
    std::vector<Frame> captured_;
    std::uint64_t received_ = 0;
    std::uint64_t dropped_ = 0;
    std::string error_;

    std::vector<Frame> trace_;
    std::set<MessageKey> trace_ids_;
    std::uint32_t trace_number_ = 0;
    std::set<MessageKey> confirmed_;
    bool replaying_ = false;
    std::size_t next_ = 0;
    std::int64_t start_ns_ = 0;
    std::int64_t max_late_ns_ = 0;
    StopReason stop_reason_ = StopReason::None;

    std::thread receiver_;
    std::thread replayer_;
};

}  // namespace craftcan
