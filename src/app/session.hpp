#pragma once

#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "analysis/dbc.hpp"
#include "analysis/edit.hpp"
#include "service/channel.hpp"
#include "service/trace_file.hpp"

namespace craftcan {

struct Trace {
    std::string name;
    std::optional<unsigned> origin;  // numéro de la trace d'origine, pour une variante
    TraceFile content;
};

// Rôle du PC : traces, DBC, décodage et préparation du rejeu. Protocole : docs/protocole.md.
// Le canal appartient au service : il reçoit une trace finale et ignore tout des signaux.
//
// Les commandes d'analyse s'exécutent dans un fil à part. Un calcul long ne retarde donc
// jamais les signes de vie du client ni un arrêt d'urgence, traités dans le fil de l'io_context.
class Session {
public:
    using Send = std::function<void(std::string message, bool binary)>;

    Session(boost::asio::io_context& io, std::filesystem::path data_directory,
            ChannelOptions channel_options, Send send);
    ~Session();

    void connected();
    void disconnected();
    void on_text(std::string_view message);
    void on_binary(std::string_view chunk);
    // Envoie l'état au client. À appeler régulièrement.
    void send_status();

private:
    struct Upload;
    struct Analysis;

    // Commandes de canal, traitées tout de suite. Renvoie false si `cmd` n'en est pas une.
    bool on_channel_command(std::uint32_t id, const std::string& cmd, const nlohmann::json& request);
    Channel& need_channel() const;

    void run(std::uint32_t id, std::function<nlohmann::json(Analysis&)> work);
    void reply(std::uint32_t id, const nlohmann::json& result);
    void fail(std::uint32_t id, const std::string& error);
    void cancel_upload();
    void begin_upload(std::uint32_t id, const nlohmann::json& request);

    boost::asio::io_context& io_;
    Send send_;
    ChannelOptions channel_options_;
    std::shared_ptr<Channel> channel_;
    // Change à chaque arrêt d'urgence, ouverture de canal ou changement de client : un
    // chargement demandé avant est alors abandonné.
    std::atomic<unsigned> load_epoch_{0};
    unsigned client_ = 0;  // change à chaque connexion : une réponse tardive ne va pas au suivant
    std::shared_ptr<Upload> upload_;
    std::shared_ptr<Analysis> analysis_;  // utilisé seulement dans le fil d'analyse
    boost::asio::thread_pool worker_{1};
};

}  // namespace craftcan
