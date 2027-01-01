// dbcppp référence l'import KCD, qui dépend de libxml2. Craft CAN ne lit que le DBC.
#include <dbcppp/Network.h>

std::map<std::string, std::unique_ptr<dbcppp::INetwork>> dbcppp::INetwork::LoadKCDFromIs(
    std::istream&) {
    return {};
}
