#include <control/controller_export.hpp>
#include <control/input_handler.hpp>

#include <iostream>

namespace {
using namespace wolf::core;
namespace pkts = moonlight::control::pkts;
} // namespace

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  auto bus = std::make_shared<events::EventBusType>();
  const auto state = immer::box<state::AppState>(
      state::AppState{.event_bus = bus,
                      .lobbies = std::make_shared<immer::atom<immer::vector<events::Lobby>>>(),
                      .running_sessions = std::make_shared<immer::atom<immer::vector<events::StreamSession>>>()});
  const auto listener = controller_export::start(state, argv[1]);
  const std::string id = "12345678-9abc-4def-8123-456789abcdef";
  auto lobby = events::Lobby{.id = id, .multi_user = false, .stop_when_everyone_leaves = false};
  lobby.connected_sessions->update([](const auto &current) { return current.push_back({"1001"}); });
  state->lobbies->update([&](const auto &current) { return current.push_back(lobby); });
  auto stream =
      events::StreamSession{.event_bus = bus, .app = std::make_shared<events::App>(events::App{}), .session_id = 1001};
  state->running_sessions->update([&](const auto &current) { return current.push_back(stream); });
  bus->fire_event(
      immer::box<events::DockerContainerCreated>{events::DockerContainerCreated{.container_id = std::string(64, 'a'),
                                                                                .session_id = id,
                                                                                .init_pid = 321,
                                                                                .started_at = "2026-12-08T10:01:00Z"}});
  auto arrival = pkts::CONTROLLER_ARRIVAL_PACKET{.controller_number = 0,
                                                 .controller_type = pkts::XBOX,
                                                 .capabilities = pkts::ANALOG_TRIGGERS};
  arrival.type = pkts::CONTROLLER_ARRIVAL;
  control::handle_input(stream, {}, &arrival);
  std::cout << "READY" << std::endl;
  std::string line;
  std::getline(std::cin, line);
  auto remove = pkts::CONTROLLER_MULTI_PACKET{};
  remove.type = pkts::CONTROLLER_MULTI;
  control::handle_input(stream, {}, &remove);
  std::cout << "REMOVED" << std::endl;
  std::getline(std::cin, line);
}
